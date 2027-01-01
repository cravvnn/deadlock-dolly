// Weather volumetric raymarch, surface coating, wet ground and hero trail passes
// (EnvRendererDX11). Volumetric raymarch, floor-layer height sampling, flow-mapped 3D
// billow erosion, edge-preserving depth normal reconstruction, DepthTexelCenter /
// SurfacePointAt render-scale depth reconstruction, WindAt open-neighbor wall pull,
// ClassifyCoatingSurface, DepositSlope, low-cap ComputeWallDrift, ScreenSpaceCornerProbe,
// BankedDriftNormal, FloorWallGradient, DriftWindRipples, RainImpulse, and
// RainDropCoalesce are adapted from Wockstajit/SourceMVM (including PR #243) under the
// MIT License: Copyright (c) 2021 advancedfx.org, Copyright (c) 2026 Wockstajit
// (SOURCE:MVM). Hero snow-trail refill decay (TrackLeft), 17-tap soft roof-edge wetness
// fade (SoakedOpenAt), and sloped surface runoff streaks (RainRunoffStreaks) are
// clean-room Deadlock Dolly implementations. See native/src/dolly_env_render_dx11.cpp.
//
// Compiled at build time by tools/compile_weather_shaders.py (embedded DXBC) and, when a
// request is not embedded, at run time through dolly_shader_cache.
//
// Compile-time specialization (each defaults to 1, the full superset):
//   ENV_COAT_SOLID  solid surface cover (snow, sand, dust, ash, fog) and hero trails
//   ENV_COAT_WET    rain coating, wet ground, puddles and footstep ripples
//   ENV_AIR_VOL     the volumetric air march (haze, plumes, kick-up puffs)
//   ENV_PLUMES      world-placed emitter plumes inside the march (implies ENV_AIR_VOL)
//   ENV_KICKUP      hero kick-up puffs and wet splashes along the view ray
// A macro at 0 only removes code whose runtime condition the renderer has already made
// false (EnvRendererDX11 select_env_shaders), so every permutation draws the same frame
// as the superset.
#ifndef ENV_COAT_SOLID
#define ENV_COAT_SOLID 1
#endif
#ifndef ENV_COAT_WET
#define ENV_COAT_WET 1
#endif
#ifndef ENV_AIR_VOL
#define ENV_AIR_VOL 1
#endif
#ifndef ENV_PLUMES
#define ENV_PLUMES 1
#endif
#ifndef ENV_KICKUP
#define ENV_KICKUP 1
#endif
#if ENV_PLUMES && !ENV_AIR_VOL
#error ENV_PLUMES requires ENV_AIR_VOL
#endif

#define EMITTERS 16
#define FOG_VOLUMES 16
#define FOG_LIGHTS 8
static const float kNoFloor = -5.0e5;
static const float kVolumeTop = 1.86;

struct EmitterGPU {
    float4 posRadius;
    float4 dirSpeed;
    float4 colorDensity;
    float4 coneHeightActive;
};

struct FogVolumeGPU {
    float4 centerShape;
    float4 axisXDensity;
    float4 axisYEdge;
    float4 axisZHeight;
    float4 halfExtentsPad;
    float4 colorPad;
};

struct FogLightGPU {
    float4 posRadius;
    float4 colorIntensity;
    float4 dirCosOuter;
    float4 hazeParams; // x=cosInner, y=beamHazeIntensity, z=hazeG, w=hazeFalloff
};

cbuffer EnvConstants : register(b0) {
    row_major float4x4 invViewProj;
    row_major float4x4 viewProj;
    float4 cameraPos;
    float4 screenInfo;
    float4 gridWindow;
    float4 windTime;
    float4 styleA;
    float4 styleB;
    float4 sunDir;
    float4 sunColor;
    float4 ambientColor;
    float4 thinColor;
    float4 denseColor;
    float4 coatingInfo;
    float4 volumeBounds;
    float4 floorDecode;
    float4 netInfo;
    float4 trailInfo;
    float4 qualityInfo;
    EmitterGPU emitters[EMITTERS];
    float4 heroes[12];
    float4 wetInfo;
    float4 ripples[32];
    float4 rippleStyle[32];
    float4 fogInfo;
    FogVolumeGPU fogVolumes[FOG_VOLUMES];
    FogLightGPU fogLights[FOG_LIGHTS];
    float4 tileGlobalInfo; // xy = tileOriginPx, zw = fullSizePx (0 when untiled)
};

Texture2D<float4> sceneColor : register(t0);
Texture2D<float> sceneDepth : register(t1);
Texture2D<float4> fluidState : register(t2);
Texture2D<float> airMap : register(t3);
Texture2D<float> topsMap : register(t4);
Texture2D<float4> floorZMap : register(t5);
Texture2D<float> streetZMap : register(t6);
Texture3D<float> gustNoise3D : register(t7);
struct ViewData {
    row_major float4x4 viewProj;
    row_major float4x4 invViewProj;
    float4 cameraPos;
    float4 right;
    float4 up;
};
StructuredBuffer<ViewData> gpuView : register(t8);
Texture3D<float> sunBake : register(t9);
Texture2D<float4> halfMarch : register(t10);
Texture2D<float> driftMap : register(t11);
Texture2D<float> wallReach : register(t14);
Texture2D<float> kickMap : register(t15);
Texture2D<float> kickNear : register(t16);
Texture2D<float> kickFar : register(t17);
struct TrailSeg {
    float4 a;
    float4 b;
    float4 style;
};
StructuredBuffer<TrailSeg> trailSegs : register(t12);
// Per texel: x the latest shot time a hero trod it, y minus the earliest (both MAX-blended).
// z minus the distance to the nearest path (MAX-blended, so the whole path's distance field,
// from which the rim pushed aside at a track's shoulders is shaped), w the latest shot time a
// hero passed within reach (no shoulder offset), so the rim fades with the track's own age.
Texture2D<float4> trailMap : register(t13);
RWTexture3D<float> sunBakeOut : register(u0);

static float4x4 gInvViewProj;
static float4x4 gViewProj;
static float3 gCamPos;

bool LoadView() {
    bool ok = true;
    if (coatingInfo.w > 0.5) {
        ViewData v = gpuView[0];
        gInvViewProj = v.invViewProj;
        gViewProj = v.viewProj;
        gCamPos = v.cameraPos.xyz;
        ok = v.cameraPos.w > 0.5;
    } else {
        gInvViewProj = invViewProj;
        gViewProj = viewProj;
        gCamPos = cameraPos.xyz;
    }
    return ok;
}

SamplerState linearClamp : register(s0);
SamplerState linearWrap : register(s1);

struct FullscreenVSOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

FullscreenVSOut FullscreenVS(uint id : SV_VertexID) {
    FullscreenVSOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float2 MapUV(float2 worldXY);
float SkyOpenAt(float2 uv, float z);
float4 GatherTops(float2 uv, out float2 f);
float BlendCells(float4 v, float2 f);
static const float kTrailSpan = 2048.0;
static const float kTrailTexels = 1024.0;
static const float kTrailCore = 7.0;
static const float kTrailFeather = 9.0;
static const float kTrailNever = -1.0e9;
static const float kTrailFade = 6.0;
static const float kTrailReach = kTrailCore + kTrailFeather + 6.0;

float2 TrailOrigin(float3 cam) {
    float texel = kTrailSpan / kTrailTexels;
    return floor(cam.xy / texel) * texel - 0.5 * kTrailSpan;
}

struct TrailVSOut {
    float4 pos : SV_Position;
    float2 world : TEXCOORD0;
    nointerpolation float4 seg : TEXCOORD1;
    nointerpolation float2 times : TEXCOORD2;
    nointerpolation float speed : TEXCOORD3;
    nointerpolation float2 heights : TEXCOORD4;
    nointerpolation float2 style : TEXCOORD5;
};

struct TrailStampOut {
    float4 trail : SV_Target0;
    float kick : SV_Target1;
};

TrailVSOut TrailStampVS(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    TrailVSOut o;
    o.pos = float4(2.0, 2.0, 0.0, 1.0);
    o.world = float2(0.0, 0.0);
    o.seg = float4(0.0, 0.0, 0.0, 0.0);
    o.times = float2(kTrailNever, kTrailNever);
    o.speed = 0.0;
    o.heights = float2(0.0, 0.0);
    o.style = float2(1.0, 1.0);
    LoadView();
    TrailSeg s = trailSegs[iid];
    float now = windTime.z;
    float through = floorDecode.w > 0.5 ? floorDecode.z : now;
    if (s.b.w > through || s.b.w <= s.a.w || s.b.w < now - kTrailFade * trailInfo.y)
        return o;
    float f = 1.0;
    float2 a = s.a.xy;
    float2 b = lerp(s.a.xy, s.b.xy, f);
    float tb = lerp(s.a.w, s.b.w, f);
    float2 dir = b - a;
    float len = length(dir);
    dir = len > 1e-3 ? dir / len : float2(1.0, 0.0);
    float2 side = float2(-dir.y, dir.x);
    float scale = s.style.x > 0.0 ? s.style.x : 1.0;
    float r = kTrailReach * scale;
    float2 corner = float2((vid == 1 || vid == 3 || vid == 4) ? 1.0 : -1.0,
                           (vid == 2 || vid == 4 || vid == 5) ? 1.0 : -1.0);
    float2 w = (corner.x < 0.0 ? a - dir * r : b + dir * r) + side * r * corner.y;
    float2 origin = TrailOrigin(gCamPos);
    float2 uv = (w - origin) / kTrailSpan;
    o.pos = float4(uv.x * 2.0 - 1.0, uv.y * 2.0 - 1.0, 0.0, 1.0);
    o.world = w;
    o.seg = float4(a, b);
    o.times = float2(s.a.w, tb);
    o.speed = length(s.b.xy - s.a.xy) / max(s.b.w - s.a.w, 1e-3);
    o.heights = float2(s.a.z, lerp(s.a.z, s.b.z, f));
    o.style = float2(scale, s.style.y);
    return o;
}

TrailStampOut TrailStampPS(TrailVSOut i) {
    float2 a = i.seg.xy, b = i.seg.zw;
    float2 ab = b - a;
    float k = saturate(dot(i.world - a, ab) / max(dot(ab, ab), 1e-6));
    float d = length(i.world - (a + ab * k));
    float dNorm = d / i.style.x;
    if (dNorm > kTrailReach)
        discard;
    float t = lerp(i.times.x, i.times.y, k);
    float shoulder = smoothstep(0.0, 1.0, saturate((dNorm - kTrailCore) / kTrailFeather));
    float footZ = lerp(i.heights.x, i.heights.y, k);
    float underRoof = 1.0 - smoothstep(0.15, 0.45, SkyOpenAt(MapUV(i.world), footZ));
    float2 tf;
    float4 tops4 = GatherTops(MapUV(i.world), tf);
    float airborne = smoothstep(20.0, 60.0, footZ - BlendCells(tops4, tf));
    underRoof = max(underRoof, airborne);
    float te = t - max(shoulder, underRoof) * kTrailFade * trailInfo.y;
    TrailStampOut o;
    float tw = t - underRoof * kTrailFade * trailInfo.y;
    o.trail = float4(te, -te, lerp(-dNorm, -kTrailReach, underRoof), tw);
    if (i.style.y < 0.5) {
        o.kick = kTrailNever;
    } else {
        float run = saturate((i.speed - 140.0) / 220.0);
        float edgeK = saturate(d / kTrailReach);
        o.kick = t - edgeK * edgeK * 2.2 - (1.0 - run) * 1.5 - underRoof * 10.0;
    }
    return o;
}

float CoverGrown(float x) {
    if (trailInfo.w <= 0.0)
        return 1.0;
    float age = max(x - trailInfo.z, 0.0);
    return min((1.0 - exp(-3.0 * age / trailInfo.w)) / (1.0 - exp(-3.0)), 1.0);
}

// Clean-room hero snow-trail refill decay: footprints gradually refill proportional to
// snowfall intensity, wind drift speed, and elapsed time so tracks fill back in during
// storms instead of remaining static forever. Returns remaining depression share in [0, 1].
float TrackLeft(float age, float fillTau, float windSpeed, float precipIntensity) {
    float effRate = 1.0 + 0.55 * saturate(precipIntensity - 0.5) +
                    0.45 * saturate(windSpeed / 320.0);
    float effTau = max(fillTau, 1.0) / effRate;
    float floorFresh = exp(-kTrailFade);
    return saturate((exp(-max(age, 0.0) / effTau) - floorFresh) / (1.0 - floorFresh));
}

float3 TrailAt(float3 p) {
    float3 result = float3(0.0, 0.0, 0.0);
    if (trailInfo.x >= 0.5) {
        float2 uv = (p.xy - TrailOrigin(gCamPos)) / kTrailSpan;
        if (all(uv > 0.0) && all(uv < 1.0)) {
            float2 g = float2(uv.x, 1.0 - uv.y) * kTrailTexels - 0.5;
            float2 f = frac(g), base = floor(g);
            float2 w0 = (1.0 - f) * (1.0 - f) * (1.0 - f) / 6.0;
            float2 w1 = (4.0 - 6.0 * f * f + 3.0 * f * f * f) / 6.0;
            float2 w3 = f * f * f / 6.0;
            float2 w2 = 1.0 - w0 - w1 - w3;
            float2 s0 = w0 + w1, s1 = w2 + w3;
            float2 c0 = (base - 0.5 + w1 / s0) / kTrailTexels;
            float2 c1 = (base + 1.5 + w3 / s1) / kTrailTexels;
            float4 m = s0.y * (s0.x * trailMap.SampleLevel(linearClamp, float2(c0.x, c0.y), 0) +
                               s1.x * trailMap.SampleLevel(linearClamp, float2(c1.x, c0.y), 0)) +
                       s1.y * (s0.x * trailMap.SampleLevel(linearClamp, float2(c0.x, c1.y), 0) +
                               s1.x * trailMap.SampleLevel(linearClamp, float2(c1.x, c1.y), 0));
            float t = m.x;
            float age = windTime.z - t;
            if (age >= 0.0) {
                float edge = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y));
                float fresh = TrackLeft(age, trailInfo.y, coatingInfo.z, styleA.y);
                float now = CoverGrown(windTime.z);
                float pressed = now > 1e-3 ? saturate(CoverGrown(t) / now) : 0.0;
                float tread = fresh * smoothstep(0.0, 0.08, edge) * pressed;
                float churn = smoothstep(2.0, 20.0, t + m.y) * smoothstep(0.05, 0.35, tread);
                float dist = -m.z;
                float rimShape = smoothstep(kTrailCore * 0.55, kTrailCore + kTrailFeather * 0.35, dist) *
                                 (1.0 - smoothstep(kTrailCore + kTrailFeather * 0.35,
                                                   kTrailCore + kTrailFeather, dist));
                float rimAge = max(windTime.z - m.w, 0.0);
                float rimFresh = TrackLeft(rimAge * 1.35, trailInfo.y, coatingInfo.z, styleA.y);
                float rim = rimShape * rimFresh * smoothstep(0.0, 0.08, edge) * pressed;
                if (tread > 0.0 || rim > 0.0) {
                    float openHere = smoothstep(0.15, 0.45, SkyOpenAt(MapUV(p.xy), p.z));
                    result = float3(tread, churn, rim) * openHere;
                }
            }
        }
    }
    return result;
}

bool IsSky(float d) {
    return cameraPos.w > 0.5 ? (d <= 1e-6) : (d >= 1.0 - 1e-6);
}

int2 DepthTexelAt(float2 px) {
    uint dw, dh;
    sceneDepth.GetDimensions(dw, dh);
    float2 dims = max(float2(dw, dh), float2(1.0, 1.0));
    float2 halfPx = 0.5 / dims;
    float2 uv = clamp((px + 0.5) * screenInfo.zw, halfPx, 1.0 - halfPx);
    return clamp(int2(floor(uv * dims)), int2(0, 0), max(int2(dw, dh) - 1, int2(0, 0)));
}

// Under render scaling (<100% FSR/DLSS) one depth texel serves several frame pixels.
// A depth sample is exact only at its own depth texel center; normals are reconstructed
// at DepthTexelCenter in whole DepthTexelStep increments, and SurfacePointAt carries the
// surface position along the local tangent plane to the frame pixel itself.
float2 DepthTexelStep() {
    uint dw, dh;
    sceneDepth.GetDimensions(dw, dh);
    float2 dims = max(float2(dw, dh), float2(1.0, 1.0));
    return max(screenInfo.xy / dims, float2(1.0, 1.0));
}

float2 DepthTexelCenter(float2 px) {
    uint dw, dh;
    sceneDepth.GetDimensions(dw, dh);
    float2 dims = max(float2(dw, dh), float2(1.0, 1.0));
    float2 center = px;
    if (float(dw) < screenInfo.x - 0.5 || float(dh) < screenInfo.y - 0.5)
        center = (float2(DepthTexelAt(px)) + 0.5) * screenInfo.xy / dims - 0.5;
    return center;
}

float ReadDepthPx(float2 px) {
    return sceneDepth.Load(int3(DepthTexelAt(px), 0));
}

float3 WorldFromPixelDepth(float2 px, float d) {
    float2 uv = (px + 0.5) * screenInfo.zw;
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 clip = float4(ndc, d, 1.0);
    float4 world = mul(gInvViewProj, clip);
    return world.xyz / max(abs(world.w), 1e-6) * (world.w < 0.0 ? -1.0 : 1.0);
}

// Intersects frame pixel `px`'s view ray with the local tangent plane `(center, normal)`
// reconstructed at the depth texel center. Edge-on planes stay clamped within +/-12.5% of reach.
float3 SurfacePointAt(float2 px, float3 center, float3 normal) {
    float farZ = cameraPos.w > 0.5 ? 1e-5 : (1.0 - 1e-5);
    float3 ray = normalize(WorldFromPixelDepth(px, farZ) - gCamPos);
    float3 toward = center - gCamPos;
    float reach = length(toward);
    float facing = dot(ray, normal);
    float along = abs(facing) > 1e-4 ? dot(toward, normal) / facing : reach;
    return gCamPos + ray * clamp(along, reach * 0.875, reach * 1.125);
}

float3 CoatingBaseNormal(float2 pixel, float depth, float3 center, float3 fallback,
                         out float cavity, out float3 depthPlane) {
    cavity = 0.0;
    depthPlane = float3(0.0, 0.0, 0.0);
    float3 bend[2];
    float bendSpan[2];
    bool both[2];
    float2 texel = DepthTexelStep();
    float3 tangent[2];
    [unroll] for (int a = 0; a < 2; ++a) {
        float2 s = a ? float2(0.0, texel.y) : float2(texel.x, 0.0);
        float2 l1 = pixel - s, l2 = pixel - 2.0 * s;
        float2 r1 = pixel + s, r2 = pixel + 2.0 * s;
        bool left = all(l2 + 0.5 > 0.0) && all(l2 + 0.5 < screenInfo.xy);
        bool right = all(r2 + 0.5 > 0.0) && all(r2 + 0.5 < screenInfo.xy);
        float dl1 = left ? ReadDepthPx(l1) : 0.0;
        float dl2 = left ? ReadDepthPx(l2) : 0.0;
        float dr1 = right ? ReadDepthPx(r1) : 0.0;
        float dr2 = right ? ReadDepthPx(r2) : 0.0;
        left = left && !IsSky(dl1) && !IsSky(dl2);
        right = right && !IsSky(dr1) && !IsSky(dr2);
        if (!left && !right) {
            depthPlane = float3(0.0, 0.0, 0.0);
            return fallback;
        }
        float el = left ? abs(2.0 * dl1 - dl2 - depth) : 1e30;
        float er = right ? abs(2.0 * dr1 - dr2 - depth) : 1e30;
        float3 wl = left ? WorldFromPixelDepth(l1, dl1) : center;
        float3 wr = right ? WorldFromPixelDepth(r1, dr1) : center;
        tangent[a] = (el < er) ? (center - wl) : (wr - center);
        float slope = ((el < er) ? (depth - dl1) : (dr1 - depth)) / texel[a];
        depthPlane[a] = slope;
        depthPlane.z += abs(slope) * (texel[a] - 1.0);
        both[a] = left && right;
        bend[a] = 0.5 * (wl + wr) - center;
        bendSpan[a] = max(0.5 * length(wr - wl), 1e-3);
    }
    float3 n = cross(tangent[0], tangent[1]);
    if (dot(n, n) < 1e-12) return fallback;
    n = normalize(n);
    n = dot(n, gCamPos - center) < 0.0 ? -n : n;
    float sum = 0.0, used = 0.0;
    [unroll] for (int b = 0; b < 2; ++b) {
        if (!both[b]) continue;
        sum += dot(bend[b], n) / bendSpan[b];
        used += 1.0;
    }
    cavity = used > 0.0 ? clamp(sum / used * 4.0, -1.0, 1.0) : 0.0;
    return n;
}

float Hash3(float3 p) {
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.x + p.y) * p.z);
}

float ValueNoise3(float3 p) {
    float3 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = Hash3(i + float3(0, 0, 0));
    float n100 = Hash3(i + float3(1, 0, 0));
    float n010 = Hash3(i + float3(0, 1, 0));
    float n110 = Hash3(i + float3(1, 1, 0));
    float n001 = Hash3(i + float3(0, 0, 1));
    float n101 = Hash3(i + float3(1, 0, 1));
    float n011 = Hash3(i + float3(0, 1, 1));
    float n111 = Hash3(i + float3(1, 1, 1));
    return lerp(lerp(lerp(n000, n100, f.x), lerp(n010, n110, f.x), f.y),
                lerp(lerp(n001, n101, f.x), lerp(n011, n111, f.x), f.y), f.z);
}

float Fbm3(float3 p) {
    return ValueNoise3(p) * 0.55 + ValueNoise3(p * 2.13 + 7.1) * 0.30 +
           ValueNoise3(p * 4.47 + 13.7) * 0.15;
}

float InterleavedGradient(float2 px) {
    return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
}

float2 MapUV(float2 worldXY) {
    return (worldXY - gridWindow.xy) * gridWindow.zw;
}

bool OnMap(float2 uv) {
    return all(uv >= 0.0) && all(uv <= 1.0);
}

float SampleOpenness(float2 uv) {
    if (!OnMap(uv)) return 1.0;
    float m = airMap.SampleLevel(linearClamp, uv, 0);
    return m > 0.5 ? 0.0 : saturate(m * 255.0 / 127.0);
}

float SampleFloorBelow(float3 p, out bool hasFloor) {
    float2 uv = MapUV(p.xy);
    hasFloor = false;
    if (!OnMap(uv)) return p.z - 64.0;
    uint mw, mh;
    floorZMap.GetDimensions(mw, mh);
    int2 mq = clamp(int2(floor(uv * float2(mw, mh))), int2(0, 0), int2(mw - 1, mh - 1));
    float4 codes = floorZMap.Load(int3(mq, 0)) * 65535.0;
    float zLim = p.z + 16.0;
    [unroll] for (int i = 0; i < 4; ++i) {
        if (codes[i] < 0.5) continue;
        float h = floorDecode.x + (codes[i] - 1.0) / 65534.0 * floorDecode.y;
        if (h <= zLim) {
            hasFloor = true;
            return h;
        }
    }
    hasFloor = true;
    return streetZMap.SampleLevel(linearClamp, uv, 0);
}

float SampleGustNoise3D(float3 q, float2 airXY, float period, float cycle) {
    float2 steady = windTime.xy;
    float3 at = float3(q.xy - steady * windTime.z, q.z) / max(period, 32.0);
    float t = windTime.z / max(cycle, 0.2);
    float a = frac(t) - 0.5;
    float b = frac(t + 0.5) - 0.5;
    float w = abs(a * 2.0);
    float2 relAir = clamp(airXY - steady, -450.0, 450.0);
    float3 drag = float3(relAir * cycle, 0.0) / max(period, 32.0);
    float na = gustNoise3D.SampleLevel(linearWrap, at - drag * a, 0);
    float nb = gustNoise3D.SampleLevel(linearWrap, at - drag * b, 0);
    return lerp(na, nb, w);
}

float PhaseHG(float cosTheta, float g) {
    float g2 = g * g;
    return (1.0 - g2) / (4.0 * 3.14159265 * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 0.08), 1.5));
}

float4 GatherTops(float2 uv, out float2 f) {
    uint w, h;
    topsMap.GetDimensions(w, h);
    float2 g = uv * float2(w, h) - 0.5;
    float2 b = floor(g);
    f = g - b;
    return topsMap.GatherRed(linearClamp, (b + 1.0) / float2(w, h));
}

float BlendCells(float4 v, float2 f) {
    return lerp(lerp(v.w, v.z, f.x), lerp(v.x, v.y, f.x), f.y);
}

float SkyOpenAt(float2 uv, float z) {
    if (!OnMap(uv)) return 1.0;
    float2 f;
    float4 tops = GatherTops(uv, f);
    f = f * f * (3.0 - 2.0 * f);
    return BlendCells(1.0 - smoothstep(14.0, 34.0, tops - z), f);
}

float SkyTap(float3 p) {
    return SkyOpenAt(MapUV(p.xy), p.z);
}

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Against a wall, the fluid's solid cells blur over a voxel band so direct reads near walls
// returned zero velocity and carried load, stopping gusts and blown snow one voxel short.
// Pull from the most open cardinal neighbor 24 HU away whenever air.w > 0.01.
float4 WindAt(float3 p) {
    float2 uv = MapUV(p.xy);
    float4 air = float4(windTime.xy, 0.0, 0.0);
    if (OnMap(uv)) {
        air = fluidState.SampleLevel(linearClamp, uv, 0);
        [branch] if (air.w > 0.01) {
            float2 reach = 24.0 * gridWindow.zw;
            [unroll] for (int k = 0; k < 4; ++k) {
                float2 stepDir = float2(k == 0 ? 1.0 : (k == 1 ? -1.0 : 0.0),
                                        k == 2 ? 1.0 : (k == 3 ? -1.0 : 0.0));
                float4 nearAir = fluidState.SampleLevel(linearClamp,
                                                        saturate(uv + stepDir * reach), 0);
                if (nearAir.w < air.w)
                    air = nearAir;
            }
        }
    }
    return air;
}

float RoofShadowAt(float2 uv, float z) {
    if (!OnMap(uv)) return 1.0;
    float2 f;
    float4 tops = GatherTops(uv, f);
    float4 lit = 1.0 - smoothstep(24.0, 160.0, tops - z);
    return lerp(0.38, 1.0, BlendCells(lit, f));
}

float DriftAt(float2 uv) {
    if (netInfo.z < 0.5 || !OnMap(uv)) return 1.0;
    return driftMap.SampleLevel(linearClamp, uv, 0) * 2.0;
}

float HeroMask(float3 p) {
    float m = 0.0;
    int count = int(netInfo.w + 0.5);
    [loop] for (int i = 0; i < 12; ++i) {
        if (i >= count) break;
        float3 d = p - heroes[i].xyz;
        float across = 1.0 - smoothstep(30.0, 42.0, length(d.xy));
        float along = step(-12.0, d.z) * (1.0 - smoothstep(104.0, 118.0, d.z));
        m = max(m, across * along);
    }
    return m;
}

float HeroFootprint(float3 p, out float soleZ) {
    float m = 0.0;
    soleZ = p.z;
    int count = int(netInfo.w + 0.5);
    [loop] for (int i = 0; i < 12; ++i) {
        if (i >= count) break;
        float3 d = p - heroes[i].xyz;
        float across = 1.0 - smoothstep(30.0, 42.0, length(d.xy));
        float along = step(-12.0, d.z) * (1.0 - smoothstep(104.0, 118.0, d.z));
        if (across * along > m) {
            m = across * along;
            soleZ = heroes[i].z;
        }
    }
    return m;
}

float WallAt(float2 uv) {
    uint w, h;
    airMap.GetDimensions(w, h);
    float2 g = uv * float2(w, h) - 0.5;
    float2 b = floor(g);
    float2 f = g - b;
    float4 m = airMap.GatherRed(linearClamp, (b + 1.0) / float2(w, h));
    return BlendCells(step(0.501, m), f);
}

float ShelterCreep(float3 p, float enclosedHere) {
    float wind = coatingInfo.z;
    if (wind < 1.0)
        return 0.0;
    float2 up = -windTime.xy / wind;
    float creep = 0.0;
    float clear = 1.0;
    float reach[5] = {16.0, 34.0, 54.0, 76.0, 98.0};
    [unroll] for (int k = 0; k < 5; ++k) {
        float2 quv = MapUV(p.xy + up * reach[k]);
        if (!OnMap(quv))
            break;
        clear *= 1.0 - smoothstep(0.15, 0.55, WallAt(quv));
        float far = reach[k] / 115.0;
        creep = max(creep, SkyOpenAt(quv, p.z) * clear * (1.0 - far * far));
    }
    creep *= 1.0 - smoothstep(0.3, 0.5, enclosedHere);
    return creep * smoothstep(40.0, 200.0, wind);
}

float DriftShaping() {
    float age = max(windTime.z - trailInfo.z, 0.0);
    return coatingInfo.y * (0.35 + 0.65 * (1.0 - exp(-age / 25.0)));
}

float CoverOpenAt(float3 p) {
    float sum = SkyOpenAt(MapUV(p.xy), p.z) * 2.0;
    [unroll] for (int k = 0; k < 6; ++k) {
        float a = k * 1.0471976 + 0.35;
        sum += SkyOpenAt(MapUV(p.xy + float2(cos(a), sin(a)) * 18.0), p.z);
    }
    return sum / 8.0;
}

// Clean-room 17-tap soft roof-edge wetness fade (Soaked openness multi-tap blur):
// 1 center tap (weight 2.0) + 8 inner ring taps at 18 HU (weight 1.0) + 8 staggered outer
// ring taps at 38 HU (weight 0.5), gated by midpoint wall solidity so rain feathers gently
// under eaves, awnings, and balconies without leaking through solid interior walls.
float SoakedOpenAt(float3 p) {
    float2 uv = MapUV(p.xy);
    float soaked = 1.0;
    if (OnMap(uv)) {
        float2 windDir = coatingInfo.z > 1.0 ? (windTime.xy / coatingInfo.z) : float2(0.0, 0.0);
        float2 slant = windDir * (10.0 * saturate(coatingInfo.z / 280.0));
        static const float3 kSoakTaps[16] = {
            float3( 1.000000,  0.000000, 18.0), float3( 0.707107,  0.707107, 18.0),
            float3( 0.000000,  1.000000, 18.0), float3(-0.707107,  0.707107, 18.0),
            float3(-1.000000,  0.000000, 18.0), float3(-0.707107, -0.707107, 18.0),
            float3( 0.000000, -1.000000, 18.0), float3( 0.707107, -0.707107, 18.0),
            float3( 0.923880,  0.382683, 38.0), float3( 0.382683,  0.923880, 38.0),
            float3(-0.382683,  0.923880, 38.0), float3(-0.923880,  0.382683, 38.0),
            float3(-0.923880, -0.382683, 38.0), float3(-0.382683, -0.923880, 38.0),
            float3( 0.382683, -0.923880, 38.0), float3( 0.923880, -0.382683, 38.0)
        };
        float sum = SkyOpenAt(uv, p.z) * 2.0;
        float wsum = 2.0;
        [loop] for (int k = 0; k < 16; ++k) {
            float2 off = kSoakTaps[k].xy * kSoakTaps[k].z + slant * (k < 8 ? 0.5 : 1.0);
            float2 qUV = MapUV(p.xy + off);
            if (!OnMap(qUV)) continue;
            float2 midUV = MapUV(p.xy + off * 0.5);
            float blocked = OnMap(midUV) ? WallAt(midUV) : 0.0;
            float w = (k < 8 ? 1.0 : 0.5) * (1.0 - 0.9 * blocked);
            sum += SkyOpenAt(qUV, p.z) * w;
            wsum += w;
        }
        soaked = sum / max(wsum, 1e-4);
    }
    return soaked;
}

float BlanketMax(int preset) {
    if (preset == 6) return 8.0;
    if (preset == 1) return 4.0;
    if (preset == 2 || preset == 4) return 2.0;
    return 0.0;
}

float BlanketTopAt(float2 xy, float z, float depth) {
    float3 tr = TrailAt(float3(xy, z));
    return depth * (1.0 - 0.6 * tr.x + 0.25 * tr.z);
}

float BlanketDepth(int preset, float amount) {
    return BlanketMax(preset) * saturate((amount * 1.45 - 0.6) / 0.9);
}

bool FloorBelowCell(int2 q, float zLim, out float h) {
    h = 0.0;
    float4 codes = floorZMap.Load(int3(q, 0)) * 65535.0;
    [unroll] for (int i = 0; i < 4; ++i) {
        if (codes[i] < 0.5) continue;
        h = floorDecode.x + (codes[i] - 1.0) / 65534.0 * floorDecode.y;
        if (h <= zLim) return true;
    }
    return false;
}

float2 FloorCellAt(int2 q, int2 dims, float zLim) {
    float h;
    bool valid = FloorBelowCell(clamp(q, int2(0, 0), dims - 1), zLim, h);
    return float2(h, valid ? 1.0 : 0.0);
}

float BlendFloorCells(float2 c0, float2 c1, float2 c2, float2 c3, float2 f, float street) {
    f = f * f * (3.0 - 2.0 * f);
    float2 cells[4] = {c0, c1, c2, c3};
    float hs[4], ws[4];
    float top = -1e9;
    [unroll] for (int k = 0; k < 4; ++k) {
        int2 o = int2(k & 1, k >> 1);
        hs[k] = cells[k].x;
        ws[k] = cells[k].y > 0.5 ? (o.x ? f.x : 1.0 - f.x) * (o.y ? f.y : 1.0 - f.y) : 0.0;
        top = max(top, hs[k] - (1.0 - saturate(ws[k] * 4.0)) * 28.0);
    }
    float sum = 0.0, wsum = 0.0;
    [unroll] for (int j = 0; j < 4; ++j) {
        float w = ws[j] * (1.0 - smoothstep(10.0, 28.0, top - hs[j]));
        sum += hs[j] * w;
        wsum += w;
    }
    return lerp(street, sum / max(wsum, 1e-4), saturate(wsum * 4.0));
}

float SampleFloorBelowSmooth(float3 p) {
    float2 uv = MapUV(p.xy);
    if (!OnMap(uv)) return p.z - 64.0;
    float street = streetZMap.SampleLevel(linearClamp, uv, 0);
    uint mw, mh;
    floorZMap.GetDimensions(mw, mh);
    int2 dims = int2(mw, mh);
    float2 g = uv * float2(mw, mh) - 0.5;
    int2 b = int2(floor(g));
    float zLim = p.z + 16.0;
    return BlendFloorCells(FloorCellAt(b, dims, zLim), FloorCellAt(b + int2(1, 0), dims, zLim),
                           FloorCellAt(b + int2(0, 1), dims, zLim),
                           FloorCellAt(b + int2(1, 1), dims, zLim), g - float2(b), street);
}

float RoundSpeck(float3 p, float cell, float density, float footprint, float seed) {
    float3 c = float3(floor(p.xy / cell), 0.0);
    if (Hash3(c + seed) > density) return 0.0;
    float2 center = (c.xy + 0.2 + 0.6 * float2(Hash3(c + seed + 1.7), Hash3(c + seed + 3.1))) * cell;
    float r = max(0.3, footprint * 0.7);
    float d = length(p.xy - center);
    return (1.0 - smoothstep(r * 0.4, r, d)) * saturate(0.09 / (r * r));
}

float EnclosureDir(float2 xy, out float2 away) {
    float s = 0.0;
    away = float2(0.0, 0.0);
    bool nearWall = true;
    if (volumeBounds.w > 0.5) {
        float2 ruv = MapUV(xy);
        if (OnMap(ruv)) {
            uint rw, rh;
            wallReach.GetDimensions(rw, rh);
            int2 rq = clamp(int2(floor(ruv * float2(rw, rh))), int2(0, 0), int2(rw, rh) - 1);
            if (wallReach.Load(int3(rq, 0)) < 0.5)
                nearWall = false;
        }
    }
    [branch] if (nearWall) {
        [unroll] for (int k = 0; k < 16; ++k) {
            float a = k * 0.3926991;
            float2 dir = float2(cos(a), sin(a));
            float2 uv = MapUV(xy + dir * ((k & 1) ? 60.0 : 36.0));
            float solid = OnMap(uv) ? saturate((airMap.SampleLevel(linearClamp, uv, 0) - 0.5) * 2.0) : 0.0;
            s += solid;
            away -= dir * solid;
        }
    }
    return s * 0.0625;
}

float Enclosure(float2 xy) {
    float2 away;
    return EnclosureDir(xy, away);
}

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Sand sheds slopes steeper than ~34 deg (angle of repose), feathered along bevelled curbs;
// snow clings to steeper roofs while vertical step risers and sheer walls receive zero top deposit.
float DepositSlope(float up, bool sand, float edgeNoise) {
    return sand ? smoothstep(0.58, 0.92, up + (edgeNoise - 0.5) * 0.14)
                : smoothstep(0.20, 0.65, up);
}

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Bilinear walkable floor height at xy at or below zMax from Dolly's 4-layer floorZMap, or
// kNoFloor when no walkable floor exists in that column.
float CoatingFloorTap(float2 xy, float zMax) {
    float result = kNoFloor;
    float2 uv = MapUV(xy);
    if (OnMap(uv)) {
        uint mw, mh;
        floorZMap.GetDimensions(mw, mh);
        int2 dims = int2(mw, mh);
        float2 g = uv * float2(mw, mh) - 0.5;
        int2 base = int2(floor(g));
        float2 t = g - float2(base);
        float hs[4], ws[4];
        float best = -1.0, refH = kNoFloor;
        [unroll] for (int k = 0; k < 4; ++k) {
            int2 q = base + int2(k & 1, k >> 1);
            hs[k] = kNoFloor;
            ws[k] = ((k & 1) ? t.x : 1.0 - t.x) * ((k >> 1) ? t.y : 1.0 - t.y) + 1e-4;
            if (any(q < 0) || any(q >= dims)) continue;
            float h;
            if (FloorBelowCell(q, zMax, h)) {
                hs[k] = h;
                if (ws[k] > best) {
                    best = ws[k];
                    refH = h;
                }
            }
        }
        if (best >= 0.0) {
            float sum = 0.0, wsum = 0.0;
            [unroll] for (int j = 0; j < 4; ++j) {
                if (hs[j] > kNoFloor * 0.5 && abs(hs[j] - refH) < 40.0) {
                    sum += hs[j] * ws[j];
                    wsum += ws[j];
                }
            }
            if (wsum > 1e-5)
                result = sum / wsum;
        }
    }
    return result;
}

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Resolves walkable floor height beneath p; if >=2 surrounding cells 64 HU out lie 16..112 HU
// lower, drops to the surrounding street height so jumpable props (cars, crates, kiosks)
// classify as props rather than ground.
float CoatingFloorHeight(float3 p, float3 surfNormal) {
    float z = CoatingFloorTap(p.xy, p.z + 14.0);
    if (z <= kNoFloor * 0.5 && abs(surfNormal.z) < 0.75) {
        float2 h = surfNormal.xy;
        float hl = length(h);
        if (hl > 0.01)
            z = CoatingFloorTap(p.xy + h * (18.0 / hl), p.z + 14.0);
    }
    [branch] if (z > kNoFloor * 0.5) {
        uint mw, mh;
        floorZMap.GetDimensions(mw, mh);
        int2 dims = int2(mw, mh);
        float2 uv = MapUV(p.xy);
        int2 c = clamp(int2(floor(uv * float2(mw, mh))), int2(0, 0), dims - 1);
        int stepCells = max(1, int(round(64.0 * float(mw) * gridWindow.z)));
        static const int2 kRing[4] = {int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1)};
        float low1 = 1e6, low2 = 1e6;
        int lowerCount = 0;
        [loop] for (int k = 0; k < 4; ++k) {
            int2 q = c + kRing[k] * stepCells;
            if (any(q < 0) || any(q >= dims)) continue;
            float nz;
            if (FloorBelowCell(q, p.z + 14.0, nz) && nz < z - 16.0 && nz > p.z - 112.0) {
                ++lowerCount;
                if (nz < low1) { low2 = low1; low1 = nz; }
                else if (nz < low2) { low2 = nz; }
            }
        }
        if (lowerCount >= 2)
            z = low2;
    }
    return z;
}

struct SurfaceClass {
    float topMask;
    float isRoof;
    float roofMod;
};

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Classifies walkable ground (isGround), elevated props (isProp), and high rooftops
// (isHighRoof) from Dolly's 4-layer floorZMap and SampleFloorBelowSmooth fallback.
SurfaceClass ClassifyCoatingSurface(float3 p, float3 surfNormal, float floorZ,
                                    bool sand, float propsOn) {
    SurfaceClass sc;
    sc.topMask = 1.0;
    sc.isRoof = 0.0;
    sc.roofMod = 1.0;
    float2 uv = MapUV(p.xy);
    if (OnMap(uv)) {
        if (floorZ > kNoFloor * 0.5) {
            float aboveFloor = p.z - floorZ;
            float isGround = 1.0 - smoothstep(10.0, 18.0, aboveFloor);
            float isProp = smoothstep(10.0, 18.0, aboveFloor) *
                           (1.0 - smoothstep(86.0, 104.0, aboveFloor));
            float isHighRoof = smoothstep(86.0, 104.0, aboveFloor);
            sc.isRoof = isHighRoof;
            float roofSand = saturate(smoothstep(185.0, 72.0, aboveFloor) * 0.55 + 0.10);
            sc.topMask = saturate(isGround + isProp * propsOn +
                                  (sand ? isHighRoof * roofSand : isHighRoof));
        } else if (surfNormal.z > 0.35) {
            uint mw, mh;
            floorZMap.GetDimensions(mw, mh);
            int2 dims = int2(mw, mh);
            int2 c = clamp(int2(floor(uv * float2(mw, mh))), int2(0, 0), dims - 1);
            int stepC = max(1, int(round(96.0 * float(mw) * gridWindow.z)));
            static const int2 kOut[4] = {int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1)};
            float nearFloor = kNoFloor;
            [loop] for (int k = 0; k < 4; ++k) {
                int2 q = c + kOut[k] * stepC;
                if (any(q < 0) || any(q >= dims)) continue;
                float h;
                if (FloorBelowCell(q, p.z + 24.0, h))
                    nearFloor = max(nearFloor, h);
            }
            if (nearFloor > kNoFloor * 0.5) {
                float rel = p.z - nearFloor;
                float isGround = 1.0 - smoothstep(24.0, 42.0, rel);
                float isMid = smoothstep(24.0, 42.0, rel) *
                              (1.0 - smoothstep(68.0, 88.0, rel));
                float isRoof = smoothstep(68.0, 88.0, rel);
                sc.isRoof = isRoof;
                float roofSand = saturate(smoothstep(185.0, 72.0, rel) * 0.55 + 0.10);
                sc.topMask = saturate(isGround + isMid * lerp(0.65, 1.0, propsOn) +
                                      (sand ? isRoof * roofSand : isRoof));
            } else {
                float street = SampleFloorBelowSmooth(p);
                float rel = p.z - street;
                sc.isRoof = smoothstep(86.0, 140.0, rel);
                sc.topMask = sand ? lerp(0.85, 0.18, sc.isRoof) : 1.0;
            }
        }
    }
    if (!sand && sc.isRoof > 0.5) {
        float pitched = smoothstep(0.96, 0.62, surfNormal.z);
        float slide = Fbm3(p * float3(0.022, 0.022, 0.035) + 9.2);
        sc.roofMod = lerp(1.0, 0.76 + 0.28 * smoothstep(0.25, 0.75, slide), pitched * 0.75);
    }
    return sc;
}

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Returns unit XY direction leaning away from nearby walls on walkable floors plus strength
// in z so floor snow/sand adjacent to a wall tilts upward to catch directional sunlight.
float3 FloorWallGradient(float3 world) {
    static const float2 kSide[4] = {
        float2(1.0, 0.0), float2(-1.0, 0.0),
        float2(0.0, 1.0), float2(0.0, -1.0)
    };
    float2 grad = float2(0.0, 0.0);
    [unroll] for (int i = 0; i < 4; ++i) {
        float2 qUV = MapUV(world.xy + kSide[i] * 28.0);
        if (!OnMap(qUV)) continue;
        float solid = WallAt(qUV);
        float closed = 1.0 - SampleOpenness(qUV);
        grad += kSide[i] * (solid * 0.75 + closed * 0.25);
    }
    float mag = length(grad);
    return float3(-grad / max(mag, 1e-3), saturate(mag * 1.6));
}

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Probes 4 reprojected depth taps around a wall base to detect concave inner corners (higher
// banked drift) and outer convex corners (halving drift height to prevent bright corner seams).
void ScreenSpaceCornerProbe(float3 p, float2 outDir, out float ssCorner, out float convexEdge) {
    ssCorner = 0.0;
    convexEdge = 0.0;
    float3 tang = float3(-outDir.y, outDir.x, 0.0);
    float3 out3 = float3(outDir, 0.0);
    static const float2 kOff[4] = {
        float2(18.0, 4.0), float2(-18.0, 4.0),
        float2(16.0, 16.0), float2(-16.0, 16.0)
    };
    [unroll] for (int k = 0; k < 4; ++k) {
        float3 probe = p + tang * kOff[k].x + out3 * kOff[k].y;
        float4 clip = mul(gViewProj, float4(probe, 1.0));
        if (clip.w <= 1.0) continue;
        float2 ndc = clip.xy / clip.w;
        if (any(abs(ndc) > 1.0)) continue;
        float2 px = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * screenInfo.xy - 0.5;
        if (any(px < 1.0) || any(px >= screenInfo.xy - 1.0)) continue;
        float d = ReadDepthPx(px);
        if (IsSky(d)) continue;
        float3 w = WorldFromPixelDepth(px, d);
        if (abs(w.z - p.z) > 28.0) continue;
        float fwd = dot(w - p, out3);
        if (fwd > 5.0 && fwd < 44.0)
            ssCorner = max(ssCorner, smoothstep(5.0, 18.0, fwd));
        if (k < 2 && fwd < -7.0)
            convexEdge = max(convexEdge, smoothstep(-7.0, -18.0, fwd));
    }
}

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Wind-sculpted asymmetric sand ripples vs elongated snow sastrugi, distance-faded by pixel footprint.
float2 DriftWindRipples(float3 p, float2 windDir, bool sand, float footprint) {
    float freq = sand ? 0.14 : 0.06;
    float fade = 1.0 - smoothstep(0.25, 1.0, footprint * freq);
    float2 lean = float2(0.0, 0.0);
    [branch] if (fade > 0.0) {
        float2 wPerp = float2(-windDir.y, windDir.x);
        float along = dot(p.xy, windDir);
        float across = dot(p.xy, wPerp);
        if (sand) {
            float warp = (Fbm3(float3(along * 0.028, across * 0.014, p.z * 0.02) + 11.3) - 0.5) * 3.4;
            float ph = along * 0.54 + warp;
            float c = cos(ph);
            float slope = (c + 0.45 * c * c) * fade;
            float patch = 0.45 + 0.55 * ValueNoise3(float3(along * 0.018, across * 0.012, 4.7));
            lean = windDir * (slope * 0.16 * patch);
        } else {
            float3 sp = float3(along * 0.032, across * 0.075, 2.3);
            float dx = ValueNoise3(sp + float3(0.25, 0.0, 0.0)) -
                       ValueNoise3(sp - float3(0.25, 0.0, 0.0));
            float dy = ValueNoise3(sp + float3(0.0, 0.25, 0.0)) -
                       ValueNoise3(sp - float3(0.0, 0.25, 0.0));
            lean = (windDir * (-dx * 0.06) + wPerp * (-dy * 0.11)) * fade;
        }
    }
    return lean;
}

struct WallDriftResult {
    float bankMask;
    float haloMask;
    float hNorm;
    float corner;
    float2 outDir;
    float above;
    float frontOpen;
};

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Low-cap wall-base drift (1.5..5 HU on walls, 5..18 HU on props) with terrace-vs-prop
// SkyTap disambiguation, ScreenSpaceCornerProbe inner/convex adjustment, and sheer-wall
// clean gate so vertical stair risers and facades never get flat white wall-paint smears.
WallDriftResult ComputeWallDrift(float3 p, float3 surfNormal, float amount, float enclosedHere,
                                 float2 windDir, bool sand, float propsOn, int preset) {
    WallDriftResult r;
    r.bankMask = 0.0;
    r.haloMask = 0.0;
    r.hNorm = 1.0;
    r.corner = 0.0;
    r.outDir = float2(1.0, 0.0);
    r.above = 1e4;
    r.frontOpen = 0.0;
    [branch] if (abs(surfNormal.z) < 0.72) {
        float2 h = surfNormal.xy;
        float hl = max(length(h), 1e-3);
        float2 outDir = h / hl;
        r.outDir = outDir;
        float front = CoatingFloorTap(p.xy + outDir * 18.0, p.z + 14.0);
        if (front <= kNoFloor * 0.5)
            front = CoatingFloorTap(p.xy + outDir * 44.0, p.z + 14.0);
        [branch] if (front > kNoFloor * 0.5) {
            float above = p.z - front;
            r.above = above;
            [branch] if (above >= -4.0 && above <= 92.0) {
                float2 frontXY = p.xy + outDir * 18.0;
                float skyFront = max(SkyTap(float3(frontXY, front + 22.0)),
                                     SkyTap(float3(p.xy + outDir * 44.0, front + 22.0)));
                float frontOpen = skyFront;
                r.frontOpen = frontOpen;
                [branch] if (frontOpen > 0.01) {
                    float mapCorner = smoothstep(0.50, 0.82, enclosedHere);
                    float ssCorner = 0.0, convexEdge = 0.0;
                    [branch] if (above > -2.0 && above < 78.0)
                        ScreenSpaceCornerProbe(p, outDir, ssCorner, convexEdge);
                    float corner = saturate(max(mapCorner, ssCorner * 0.92)) *
                                   (1.0 - 0.55 * convexEdge);
                    r.corner = corner;
                    float catchWind = dot(outDir, windDir);
                    float driftBias = lerp(1.0, DriftAt(MapUV(frontXY)), DriftShaping());
                    float windPile = sand
                        ? lerp(0.68, 1.40, saturate(catchWind * 0.5 + 0.5) * 0.65 + corner * 0.45)
                        : lerp(0.85, 1.32, saturate(abs(catchWind) * 0.65 + corner * 0.45));
                    windPile *= clamp(driftBias, 0.75, 1.30);
                    float presetScale = (preset == 2 || preset == 4) ? 0.65 : 1.0;
                    float depthScale = lerp(0.55, 1.35, saturate(amount * 1.15)) *
                                       saturate(amount * 1.35) * presetScale;
                    float broad = Fbm3(p * float3(0.014, 0.014, 0.018) + 41.7);
                    float rag = Fbm3(p * float3(0.065, 0.065, 0.080) + 19.3) * 0.68 +
                                ValueNoise3(p * float3(0.24, 0.24, 0.30) + 5.1) * 0.32;
                    float tongues = rag * rag;
                    float isProp = 0.0;
                    [branch] if (above < 86.0) {
                        isProp = SkyTap(float3(p.xy - outDir * 14.0, front + 112.0)) *
                                 (1.0 - SkyTap(float3(p.xy - outDir * 30.0, front + 30.0)));
                        // Terrace-vs-prop disambiguation: a retaining wall continues solid
                        // low down and open above at 130 HU behind the face; a car/crate ends.
                        [branch] if (isProp > 0.25) {
                            isProp *= 1.0 - SkyTap(float3(p.xy - outDir * 130.0, front + 112.0)) *
                                            (1.0 - SkyTap(float3(p.xy - outDir * 130.0, front + 30.0)));
                        }
                    }
                    float wallH = lerp(1.5, sand ? 4.0 : 5.0, broad) + tongues * (sand ? 2.5 : 3.5);
                    float propH = lerp(sand ? 5.0 : 7.0, sand ? 14.0 : 18.0, broad) +
                                  tongues * (sand ? 6.0 : 8.0);
                    float baseH = lerp(wallH, propH, isProp);
                    float cornerMul = lerp(0.85, 1.9, smoothstep(0.08, 0.92, corner));
                    float driftHeight = clamp(baseH * cornerMul * windPile * depthScale *
                                              lerp(1.0, 0.48, convexEdge),
                                              1.0, lerp(14.0, 30.0, isProp));
                    float hNorm = saturate(above / driftHeight);
                    r.hNorm = hNorm;
                    float grain = ValueNoise3(p * float3(0.32, 0.32, 0.40) + 11.9);
                    float bankMask = (1.0 - smoothstep(0.45, 1.05, hNorm + (grain - 0.5) * 0.35)) *
                                     smoothstep(-3.0, 0.5, above) *
                                     lerp(1.0, saturate(propsOn), isProp);
                    float propSpots = 0.0;
                    [branch] if (propsOn > 0.01 && above > driftHeight && above < 86.0) {
                        [branch] if (isProp > 0.25) {
                            float spot = Fbm3(p * float3(0.07, 0.07, 0.07) + 7.7) * 0.62 +
                                         ValueNoise3(p * float3(0.24, 0.24, 0.24) + 23.1) * 0.38;
                            float low = 1.0 - saturate((above - driftHeight) / 38.0);
                            float shoulder = saturate(surfNormal.z * 3.0);
                            propSpots = smoothstep(sand ? 0.50 : 0.56, sand ? 0.70 : 0.74,
                                                   spot + 0.10 * low + 0.14 * shoulder) *
                                        (sand ? 0.65 : 0.38) * propsOn *
                                        smoothstep(0.25, 0.90, isProp);
                            // Sheer-wall clean gate: snow rests on upward-leaning prop shoulders,
                            // never smudging flat vertical walls.
                            if (!sand)
                                propSpots *= smoothstep(0.06, 0.24, surfNormal.z);
                        }
                    }
                    r.bankMask = max(bankMask, propSpots) * frontOpen;
                    float haloH = min(sand ? 10.0 : 12.0, 1.0 + driftHeight * 0.6);
                    r.haloMask = smoothstep(0.58, 0.96, hNorm) *
                                 (1.0 - smoothstep(0.0, haloH, above - driftHeight)) *
                                 (0.40 + 0.60 * rag) * frontOpen * saturate(amount * 1.2);
                }
            }
        }
    }
    return r;
}

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Tilts banked wall-base snow/sand normals upward so drifts catch directional sunlight cleanly.
float3 BankedDriftNormal(float3 surfNormal, float2 outDir, float hNorm, float corner,
                         float bankWeight, bool sand) {
    float footUp = lerp(0.88, sand ? 0.72 : 0.76, smoothstep(0.0, 0.22, hNorm));
    float bankUp = lerp(footUp, sand ? 0.42 : 0.48, smoothstep(0.18, 0.95, hNorm));
    bankUp = min(bankUp * lerp(1.0, 1.10, corner), 0.94);
    float horiz = sqrt(saturate(1.0 - bankUp * bankUp));
    float3 bankN = normalize(float3(outDir * horiz, bankUp));
    float crestFade = 1.0 - smoothstep(0.82, 1.0, hNorm) * 0.55;
    return normalize(lerp(surfNormal, bankN, saturate(bankWeight * 1.25) * crestFade));
}

float3 SkyReflection(float3 r) {
    float up = saturate(r.z);
    float3 horizon = ambientColor.rgb * 1.15 + sunColor.rgb * 0.12;
    float3 zenith = ambientColor.rgb * 0.8;
    float s = saturate(dot(r, sunDir.xyz));
    return lerp(horizon, zenith, sqrt(up)) + sunColor.rgb * (pow(s, 900.0) * 5.0 + pow(s, 48.0) * 0.2);
}

bool ReflectProbe(float3 q, out float behind, out float2 uv) {
    behind = -1.0;
    uv = float2(0.0, 0.0);
    float4 clip = mul(gViewProj, float4(q, 1.0));
    if (clip.w <= 1e-3) return false;
    float2 ndc = clip.xy / clip.w;
    if (any(abs(ndc) > 1.0)) return false;
    uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    float2 px = uv * screenInfo.xy - 0.5;
    float d = ReadDepthPx(px);
    if (IsSky(d)) return true;
    behind = length(q - gCamPos) - length(WorldFromPixelDepth(px, d) - gCamPos);
    return true;
}

float4 PuddleReflection(float3 p, float3 r, float footprint) {
    float3 sky = SkyReflection(r);
    if (denseColor.w < 0.5) return float4(sky, 0.0);
    r.z = max(r.z, 0.03);
    r = normalize(r);
    bool hq = qualityInfo.x > 0.5;
    int maxSteps = hq ? 20 : 12;
    int refineSteps = hq ? 5 : 4;
    float dtGrow = hq ? 1.18 : 1.25;
    float fadeStart = hq ? 500.0 : 380.0;
    float fadeEnd = hq ? 820.0 : 600.0;
    float prevT = 0.0, t = 4.0 + 6.0 * Hash3(float3(p.xy, 3.0)), dt = hq ? 8.0 : 10.0;
    [loop] for (int i = 0; i < maxSteps; ++i) {
        float behind;
        float2 uv;
        if (!ReflectProbe(p + r * t, behind, uv)) break;
        float thickness = max(24.0, dt * 1.5);
        if (behind > 0.0 && behind < thickness) {
            float depthIn = behind;
            float a = prevT, b = t;
            [loop] for (int k = 0; k < refineSteps; ++k) {
                float m = 0.5 * (a + b);
                float bm;
                float2 um;
                if (ReflectProbe(p + r * m, bm, um) && bm > 0.0) {
                    b = m;
                    uv = um;
                } else {
                    a = m;
                }
            }
            float2 border = min(uv, 1.0 - uv);
            float conf = smoothstep(0.0, 0.06, min(border.x, border.y)) *
                         (1.0 - smoothstep(fadeStart, fadeEnd, b)) *
                         (1.0 - smoothstep(0.5, 1.0, depthIn / thickness));
            float3 hit = sceneColor.SampleLevel(linearClamp, uv, 0).rgb;
            return float4(lerp(sky, hit, conf), conf);
        }
        prevT = t;
        t += dt;
        dt *= dtGrow;
    }
    return float4(sky, 0.0);
}

float PuddleAmount(float3 p, float3 n, float coat, float open, float cavity) {
    float flat = smoothstep(0.9, 0.985, n.z);
    if (flat * open <= 0.001) return 0.0;
    float2 warp = float2(Fbm3(float3(p.xy * 0.0022, 4.1)) - 0.5,
                         Fbm3(float3(p.xy * 0.0022 + 19.3, 8.7)) - 0.5) * 42.0;
    float2 q = p.xy + warp;
    float hollow = Fbm3(float3(q * 0.0034, 7.3)) +
                   (Fbm3(float3(q * 0.019, 2.9)) - 0.5) * 0.14;
    float drainBias = (DriftAt(MapUV(p.xy)) - 1.0) * 0.08;
    hollow += drainBias;
    float threshold = 0.93 - 0.45 * coat;
    float depth = saturate((hollow - threshold) / 0.24);
    return smoothstep(0.0, 0.35, depth) * flat * open;
}

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Non-circular, stochastically sparse capillary ripples: skips ~68% of cell cycles for faster
// ALU and natural sparsity, breaks circularity with 2/3/5-lobe harmonic wobble and broken
// crest arcs, and early-outs completely once footprint >= 0.6.
float2 RainImpulse(float2 uv, float footprint, float time) {
    float2 gradient = float2(0.0, 0.0);
    [branch] if (footprint < 0.6) {
        float2 base = floor(uv);
        [loop] for (int y = -1; y <= 1; ++y) {
            [loop] for (int x = -1; x <= 1; ++x) {
                float2 cell = base + float2(x, y);
                float seed = Hash3(float3(cell, 13.7));
                float speed = 0.68 + 0.38 * Hash3(float3(cell + 19.3, 16.8));
                float cycle = time * speed * 1.35 + seed * 19.0;
                float age = frac(cycle);
                float event = floor(cycle);
                if (Hash3(float3(cell, event * 1.73 + 11.7)) < 0.68) continue;
                float2 center = cell + 0.18 +
                                0.64 * float2(Hash3(float3(cell, event)),
                                              Hash3(float3(cell + 47.0, event)));
                float2 q = uv - center;
                float r = length(q);
                float ang = r > 1e-4 ? atan2(q.y, q.x) : 0.0;
                float s1 = seed * 6.2831853;
                float s2 = Hash3(float3(cell + 31.0, event)) * 6.2831853;
                float wob = 1.0 + 0.14 * sin(2.0 * ang + s1) + 0.11 * sin(3.0 * ang - s2) +
                            0.07 * cos(5.0 * ang + s1 * 1.7);
                float rw = r * wob;
                float wave = rw - age * 0.68;
                float envelope = (1.0 - smoothstep(0.26, 0.72, age)) * smoothstep(0.0, 0.035, age);
                float band = max(0.045, footprint * 0.7);
                float arcBreak = smoothstep(0.16, 0.84,
                                            0.52 + 0.48 * sin(3.0 * ang + s2 + age * 4.0));
                float ring = -wave / band * exp(-wave * wave / (band * band)) * envelope * arcBreak;
                float bead = exp(-dot(q, q) / 0.005) * exp(-age * 11.0);
                gradient += q / max(r, 0.001) * (ring * 0.22 + bead * 0.28);
            }
        }
        gradient *= (1.0 - smoothstep(0.15, 0.6, footprint));
    }
    return gradient;
}

// Adapted from Wockstajit/SourceMVM PR #243 (MIT License, Copyright (c) 2026 Wockstajit).
// Continuous 3x3 metaball droplet-to-clump coalescence in wet/dry transition fringes under
// eaves and doorways (strictly gated to localWet in (0.02, 0.90) and dist < 700 HU).
float RainDropCoalesce(float3 p, float localWet, float clumpBias, float dist) {
    float result = localWet;
    [branch] if (localWet > 0.02 && localWet < 0.90 && dist < 700.0) {
        float fade = 1.0 - smoothstep(460.0, 700.0, dist);
        float2 u = p.xy * 0.24;
        float2 base = floor(u);
        float metaball = 0.0;
        [loop] for (int y = -1; y <= 1; ++y) {
            [loop] for (int x = -1; x <= 1; ++x) {
                float2 cell = base + float2(x, y);
                float h1 = Hash3(float3(cell, 17.3));
                float h2 = Hash3(float3(cell + 29.1, 5.7));
                float arrival = lerp(h1, 1.0 - clumpBias, 0.44) * 0.72;
                float growth = saturate((localWet - arrival) / max(1.0 - arrival, 0.15));
                if (growth <= 0.0) continue;
                float2 ctr = cell + 0.16 + 0.68 * float2(h1, h2);
                float2 d = u - ctr;
                float r = length(d);
                float ang = r > 1e-4 ? atan2(d.y, d.x) : 0.0;
                float wob = 1.0 + 0.16 * sin(3.0 * ang + h1 * 19.0) +
                            0.08 * cos(5.0 * ang - h2 * 13.0);
                float rad = lerp(0.14, 0.74, pow(growth, 0.85));
                float wick = 1.0 - smoothstep(rad * 0.35, rad, r * wob);
                metaball += wick * (0.68 + 0.55 * growth);
            }
        }
        float2 su = p.xy * 0.55;
        float2 sc = floor(su);
        float sh1 = Hash3(float3(sc, 41.2));
        float sh2 = Hash3(float3(sc + 13.7, 9.4));
        float sArr = lerp(sh1, 1.0 - clumpBias, 0.35) * 0.8;
        float sGrow = saturate((localWet - sArr) / 0.35);
        float speck = (1.0 - smoothstep(0.08, 0.32 * sGrow + 0.05,
                                        length(su - (sc + 0.2 + 0.6 * float2(sh1, sh2))))) * sGrow;
        float coal = smoothstep(0.42, 0.92, metaball + speck * 0.5);
        result = lerp(localWet, coal, fade);
    }
    return result;
}

// Clean-room sloped and vertical surface rain runoff streaks: gravity-aligned rivulets
// streaming downhill along pitched roofs, ramps, and wet facades. Returns float3(streakMask,
// crossSlopeTilt, downSlopeTilt), distance-faded past 680 HU.
float3 RainRunoffStreaks(float3 p, float3 surfNormal, float time, float wet, float dist) {
    float3 outStreak = float3(0.0, 0.0, 0.0);
    float slopeMask = smoothstep(0.95, 0.35, surfNormal.z) *
                      smoothstep(-0.35, -0.05, surfNormal.z);
    [branch] if (slopeMask > 0.01 && wet > 0.04 && dist < 680.0) {
        float fade = (1.0 - smoothstep(420.0, 680.0, dist)) * slopeMask *
                     smoothstep(0.04, 0.25, wet);
        float2 hN = surfNormal.xy;
        float hLen = max(length(hN), 1e-3);
        float2 outXY = hN / hLen;
        float2 sideXY = float2(-outXY.y, outXY.x);
        float across = dot(p.xy, sideXY);
        float3 downVec = float3(0.0, 0.0, -1.0) - surfNormal * (-surfNormal.z);
        float downLen = length(downVec);
        float3 downDir = downLen > 1e-3 ? (downVec / downLen) : float3(0.0, 0.0, -1.0);
        float downCoord = dot(p, downDir);
        float flowRate = lerp(18.0, 44.0, saturate(1.0 - surfNormal.z)) * (0.65 + 0.35 * styleA.y);
        float meander = (ValueNoise3(float3(across * 0.08, downCoord * 0.035, 3.1)) - 0.5) * 4.5;
        float lane = (across + meander) * 0.28;
        float laneId = floor(lane);
        float laneF = frac(lane) - 0.5;
        float laneSeed = Hash3(float3(laneId, floor(downCoord * 0.018), 51.3));
        float pulse = ValueNoise3(float3(laneId * 1.7, (downCoord - time * flowRate) * 0.045,
                                         laneSeed * 7.0));
        float finePulse = ValueNoise3(float3((across + meander * 0.5) * 0.55,
                                             (downCoord - time * flowRate * 1.35) * 0.09, 19.7));
        float rivulet = (1.0 - smoothstep(0.08, 0.28, abs(laneF))) * smoothstep(0.46, 0.78, pulse);
        float trickle = smoothstep(0.60, 0.86, finePulse) * 0.55;
        float streak = saturate(max(rivulet, trickle)) * fade;
        float crossTilt = clamp(-laneF * 4.2, -1.0, 1.0) * rivulet * fade;
        float downTilt = (finePulse - 0.5) * 0.6 * streak;
        outStreak = float3(streak, crossTilt, downTilt);
    }
    return outStreak;
}

float3 ApplyWetness(float3 baseColor, float3 surfPos, float3 surfNormal, float3 viewDir,
                    float coat, float open, float cavity, float footprint, float hitDist) {
    float upMask = smoothstep(0.28, 0.78, surfNormal.z);
    float openWet = open;
    [branch] if (upMask > 0.35 && open > 0.02 && open < 0.90 && hitDist < 700.0) {
        float clumpBias = Fbm3(float3(surfPos.xy * 0.042, 6.1));
        openWet = RainDropCoalesce(surfPos, open, clumpBias, hitDist);
    }
    float wet = saturate(coat * 3.0) * openWet * lerp(0.32, 1.0, upMask);
    // Patchy vertical/sloped wall wetness instead of one uniform darkened sheet.
    [branch] if (surfNormal.z < 0.65 && wet > 0.001) {
        float blot = Fbm3(surfPos * float3(0.03, 0.03, 0.011) + 71.3) * 0.65 +
                     ValueNoise3(surfPos * float3(0.11, 0.11, 0.035) + 8.1) * 0.35;
        wet *= lerp(0.22, 1.0, smoothstep(0.40, 0.64, blot));
    }
    if (wet <= 0.001) return baseColor;
    bool hq = qualityInfo.x > 0.5;

    float3 runoff = RainRunoffStreaks(surfPos, surfNormal, windTime.z, wet, hitDist);
    float luma = dot(baseColor, float3(0.2126, 0.7152, 0.0722));
    float maxC = max(baseColor.r, max(baseColor.g, baseColor.b));
    float minC = min(baseColor.r, min(baseColor.g, baseColor.b));
    float chroma = maxC - minC;
    float snowGround = smoothstep(0.48, 0.72, luma) * (1.0 - smoothstep(0.10, 0.24, chroma));
    float lit = lerp(0.35, 1.0, saturate(luma / 0.25));
    float dampVar = lerp(0.88, 1.12, ValueNoise3(float3(surfPos.xy * 0.018, 4.7)));
    float3 soaked = lerp(float3(luma, luma, luma), baseColor, 1.0 + 0.16 * wet * (1.0 - snowGround));
    float soakDark = lerp(0.58, 0.88, snowGround);
    float3 color = soaked * lerp(1.0, soakDark, saturate(wet * dampVar));
    color *= 1.0 - runoff.x * 0.18;

    float3 wetNormal = surfNormal;
    if (runoff.x > 0.005) {
        float2 hN = surfNormal.xy;
        float hLen = max(length(hN), 1e-3);
        float3 sideAxis = float3(-hN.y / hLen, hN.x / hLen, 0.0);
        float3 downVec = float3(0.0, 0.0, -1.0) - surfNormal * (-surfNormal.z);
        float downLen = length(downVec);
        float3 downAxis = downLen > 1e-3 ? (downVec / downLen) : float3(0.0, 0.0, -1.0);
        wetNormal = normalize(wetNormal + (sideAxis * runoff.y + downAxis * runoff.z) * 0.35);
    }

    float stir = saturate(styleA.y) * openWet * upMask;
    float2 rainSlope = float2(0.0, 0.0);
    [branch] if (stir > 0.001) {
        float scale0 = 0.065;
        rainSlope = RainImpulse(surfPos.xy * scale0, footprint * scale0, windTime.z);
        if (hq) {
            float scale1 = 0.105;
            rainSlope += RainImpulse(surfPos.xy * scale1 + float2(17.3, -9.1),
                                     footprint * scale1, windTime.z * 1.12 + 4.7) * 0.55;
        }
        rainSlope *= stir;
        wetNormal = normalize(wetNormal + float3(rainSlope * 0.48, 0.0));
    }

    float nv = saturate(dot(wetNormal, viewDir));
    float film = 0.025 + 0.975 * pow(1.0 - nv, 5.0);
    float3 sun = normalize(sunDir.xyz);
    float3 halfVec = normalize(sun + viewDir);
    float nh = saturate(dot(wetNormal, halfVec));
    float specSheen = (pow(nh, 42.0) * 0.26 + pow(nh, 140.0) * 0.45) * lit;
    float sheenMask = saturate(wet * upMask + runoff.x * 0.65);
    color += SkyReflection(reflect(-viewDir, wetNormal)) * film * sheenMask * (0.42 * dampVar) *
                 lerp(1.0, 0.45, snowGround) +
             sunColor.rgb * specSheen * sheenMask * dampVar * lerp(1.0, 0.65, snowGround);

    float puddle = PuddleAmount(surfPos, surfNormal, coat, openWet, cavity) *
                   lerp(1.0, 0.22, snowGround);
    float meniscus = smoothstep(0.0, 0.25, puddle) * (1.0 - smoothstep(0.25, 0.65, puddle));
    color *= lerp(1.0, lerp(0.86, 0.96, snowGround), meniscus);

    if (puddle > 0.001) {
        float3 pn = normalize(float3(rainSlope * 0.85, 1.0));
        float pnv = saturate(dot(pn, viewDir));
        float fresnel = 0.02 + 0.98 * pow(1.0 - pnv, 5.0);
        float4 mirror = PuddleReflection(surfPos, reflect(-viewDir, pn), footprint);
        float3 water = baseColor * lerp(lerp(0.56, 0.84, snowGround),
                                        lerp(0.44, 0.78, snowGround), puddle);
        float mirrorStr = fresnel * lerp(1.0, 0.35, snowGround);
        float3 pool = lerp(water, mirror.rgb * lerp(lit, 1.0, mirror.a), mirrorStr);
        color = lerp(color, pool, puddle);
    }
    return color;
}

static const float kFootRippleLife = 1.3;
float2 FootRippleSlope(float3 p, out float ring) {
    ring = 0.0;
    float2 slope = float2(0.0, 0.0);
    int count = min(int(wetInfo.y + 0.5), 32);
    [loop] for (int k = 0; k < count; ++k) {
        float age = windTime.z - ripples[k].w;
        if (age < 0.0 || age >= kFootRippleLife) continue;
        if (abs(p.z - ripples[k].z) > 40.0) continue;
        float2 d = p.xy - ripples[k].xy;
        float dist = length(d);
        float radius = 4.0 + age * 58.0;
        float width = 3.5 + age * 5.0;
        float u = (dist - radius) / width;
        if (abs(u) > 3.0) continue;
        float env = exp(-u * u);
        float k2 = 1.9 / width;
        float r = dist - radius;
        float ds = ((-2.0 * u / width) * cos(k2 * r * 3.14159) - k2 * 3.14159 * sin(k2 * r * 3.14159)) * env;
        float life = 1.0 - age / kFootRippleLife;
        float fade = smoothstep(0.0, 0.05, age) * life * life * rippleStyle[k].x;
        slope += (d / max(dist, 1e-3)) * (ds * fade * width);
        ring += env * fade;
    }
    return slope;
}

float3 ApplyWetGround(float3 baseColor, float3 p, float3 n, float3 viewDir, float hitDist,
                      int preset) {
    float flat = smoothstep(0.80, 0.97, n.z);
    if (flat <= 0.001) return baseColor;
    float heroMask = HeroMask(p);
    if (heroMask >= 0.999) return baseColor;
    float amount = saturate(wetInfo.x);
    float wet = amount * flat;
    float soak = preset == 5 ? 0.45 : 1.0;
    float luma = dot(baseColor, float3(0.2126, 0.7152, 0.0722));
    float maxC = max(baseColor.r, max(baseColor.g, baseColor.b));
    float minC = min(baseColor.r, min(baseColor.g, baseColor.b));
    float snowGround = smoothstep(0.48, 0.72, luma) * (1.0 - smoothstep(0.10, 0.24, maxC - minC));
    float lit = lerp(0.35, 1.0, saturate(luma / 0.25));
    float3 deep = lerp(float3(luma, luma, luma), baseColor, lerp(1.12, 1.0, snowGround));
    float3 color = lerp(baseColor, deep * lerp(0.62, 0.88, snowGround), saturate(wet * soak));

    float2 warp = float2(Fbm3(float3(p.xy * 0.0019, 5.3)) - 0.5,
                         Fbm3(float3(p.xy * 0.0019 + 31.7, 2.1)) - 0.5) * 48.0;
    float basin = Fbm3(float3((p.xy + warp) * 0.0031, 9.1)) +
                  (Fbm3(float3((p.xy + warp) * 0.017, 6.4)) - 0.5) * 0.12;
    float threshold = 0.97 - 0.52 * amount;
    float puddle = smoothstep(0.0, 0.3, saturate((basin - threshold) / 0.22)) * flat *
                   lerp(1.0, 0.22, snowGround);

    float invFullH = tileGlobalInfo.w > 0.5 ? (1.0 / tileGlobalInfo.w) : screenInfo.w;
    float footprint = hitDist * 2.0 * invFullH;
    float resolve = 1.0 - smoothstep(1.5, 6.0, footprint);
    float water = saturate(puddle + 0.4 * wet) * resolve;
    float ring = 0.0;
    float2 rs = (water > 0.001 && wetInfo.y > 0.5) ? FootRippleSlope(p, ring)
                                                   : float2(0.0, 0.0);
    float3 wn = normalize(float3(n.xy - rs * (0.55 * water), n.z));

    float nv = saturate(dot(wn, viewDir));
    float fresnel = 0.02 + 0.98 * pow(1.0 - nv, 5.0);
    float3 sun = normalize(sunDir.xyz);
    float3 hvec = sun + viewDir;
    float hlen = length(hvec);
    float nh = hlen > 1e-4 ? saturate(dot(wn, hvec / hlen)) : 0.0;
    float spec = (pow(nh, 60.0) * 0.3 + pow(nh, 220.0) * 0.6) * lit;
    float3 sky = SkyReflection(reflect(-viewDir, wn));
    color += (sky * fresnel * (0.3 + 0.7 * puddle) * lerp(1.0, 0.45, snowGround) +
              sunColor.rgb * spec * lerp(1.0, 0.65, snowGround)) * wet;
    if (puddle > 0.001) {
        float4 mirror = PuddleReflection(p, reflect(-viewDir, wn), footprint);
        float3 pool = lerp(baseColor * lerp(0.48, 0.80, snowGround),
                           mirror.rgb * lerp(lit, 1.0, mirror.a),
                           fresnel * lerp(1.0, 0.35, snowGround));
        color = lerp(color, pool, puddle * amount);
    }
    color += sky * (0.18 * saturate(ring) * water * amount);
    return lerp(color, baseColor, heroMask);
}

float3 ApplySurfaceCoating(float3 baseColor, float3 surfPos, float3 surfNormal, float3 viewDir,
                           float cavity, float hitDist, float2 px, float slopeTaper,
                           float onFloor, float depth, float3 depthPlane) {
    float coat = styleB.y * coatingInfo.x;
    if (sunDir.w < 0.5 || coat <= 0.001) return baseColor;
    int preset = int(styleA.x + 0.5);
    float heroMask = (preset == 5) ? HeroMask(surfPos) : 0.0;
    if (heroMask >= 0.999) return baseColor;

    float2 uv = MapUV(surfPos.xy);
    float invFullH = tileGlobalInfo.w > 0.5 ? (1.0 / tileGlobalInfo.w) : screenInfo.w;
    float footprint = hitDist * 2.0 * invFullH;
#if ENV_COAT_WET
    if (preset == 5) {
        float wetOpen = SoakedOpenAt(surfPos);
        return lerp(ApplyWetness(baseColor, surfPos, surfNormal, viewDir, coat, wetOpen, cavity,
                                 footprint, hitDist),
                    baseColor, heroMask);
    }
#endif
#if !ENV_COAT_SOLID
    return baseColor;
#else
    float open = CoverOpenAt(surfPos);
    bool sandy = (preset == 1 || preset == 2);
    bool hasDrift = (preset == 6 || preset == 1 || preset == 2 || preset == 4);
    float noise = Fbm3(surfPos * 0.0085);
    float upMask = DepositSlope(surfNormal.z, sandy, noise);

    float amount = coat * lerp(1.0, DriftAt(uv), DriftShaping());
    float2 away = float2(0.0, 0.0);
    float enclosedHere = 0.0;
    if (hasDrift) {
        enclosedHere = EnclosureDir(surfPos.xy, away);
        amount *= 1.0 + 0.35 * smoothstep(0.15, 0.4, enclosedHere) +
                  0.6 * smoothstep(0.38, 0.62, enclosedHere);
    }
    if (open < 0.75)
        open = max(open, 0.75 * ShelterCreep(surfPos, hasDrift ? enclosedHere
                                                               : Enclosure(surfPos.xy)));

    float4 localAir = WindAt(surfPos);
    float2 localWindXY = length(localAir.xy) > 2.0 ? localAir.xy : windTime.xy;
    float localWindLen = length(localWindXY);
    float2 windDir = localWindLen > 1.0 ? (localWindXY / localWindLen) : float2(1.0, 0.0);
    float propsOn = 1.0;

    float floorZ = CoatingFloorHeight(surfPos, surfNormal);
    SurfaceClass sc = ClassifyCoatingSurface(surfPos, surfNormal, floorZ, sandy, propsOn);

    float top = 0.0;
    if (upMask * open > 0.0) {
        // Under-arch / overhang thinning: taper snow smoothly under Midtown bridges and arches.
        float archFeather = (preset == 6) ? smoothstep(0.08, 0.72, open) : 1.0;
        top = saturate(amount * 1.45) * lerp(0.82, 1.12, noise) * upMask * open *
              lerp(0.28, 1.0, archFeather) * sc.topMask * sc.roofMod;
    }
    float fine = 1.0 - saturate(footprint / 4.0);
    if (fine > 0.0 && top > 0.0 && (sandy || top < 1.0))
        top *= 1.0 + (Fbm3(float3(surfPos.xy * 0.07, 3.1)) - 0.5) * 0.5 * fine * (1.0 - top);
    if (sandy)
        top *= 1.0 - 0.15 * smoothstep(0.35, 0.7, ValueNoise3(float3(surfPos.xy * 0.0045, 11.0)));
    top = saturate(top);

    WallDriftResult wd;
    wd.bankMask = 0.0;
    wd.haloMask = 0.0;
    wd.hNorm = 1.0;
    wd.corner = 0.0;
    wd.outDir = float2(1.0, 0.0);
    wd.above = 1e4;
    wd.frontOpen = 0.0;
    if (hasDrift && abs(surfNormal.z) < 0.72) {
        wd = ComputeWallDrift(surfPos, surfNormal, amount, enclosedHere, windDir, sandy,
                              propsOn, preset);
    }
    float wall = wd.bankMask * saturate(amount * 1.45);
    float bankWeight = wall * smoothstep(0.72, 0.30, surfNormal.z);
    float floorBank = (hasDrift && surfNormal.z >= 0.60 && enclosedHere > 0.10)
                          ? saturate(smoothstep(0.10, 0.68, enclosedHere)) *
                                smoothstep(0.60, 0.82, surfNormal.z)
                          : 0.0;
    float wallHalo = hasDrift ? wd.haloMask : 0.0;

    float3 trailPos = surfPos;
    float rimOcc = 0.0;
    float3 trailAtSurf = float3(0.0, 0.0, 0.0);
    bool haveSurf = false;
    {
        float fade = (1.0 - smoothstep(1200.0, 1600.0, hitDist)) * smoothstep(0.26, 0.5, viewDir.z);
        float depth = BlanketDepth(preset, amount) * upMask * open * fade * slopeTaper;
        float soles;
        float onHero = HeroFootprint(surfPos, soles) * smoothstep(1.0, 3.0, surfPos.z - soles);
        if (depth > 0.5 && trailInfo.x > 0.5 && onHero <= 0.0) {
            float rise = dot(viewDir, surfNormal) / max(surfNormal.z, 0.3);
            float across = max(length(viewDir.xy), 1e-3);
            float sMax = min(depth * 1.35 / max(rise, 0.05), 32.0 / across);
            float3 far3 = TrailAt(float3(surfPos.xy + viewDir.xy * sMax, surfPos.z));
            float3 here3 = TrailAt(surfPos);
            trailAtSurf = here3;
            haveSurf = true;
            if (max(max(far3.x, far3.z), max(here3.x, here3.z)) > 0.001) {
                float sPrev = sMax;
                float ePrev = sMax * rise - depth * (1.0 - 0.6 * far3.x + 0.25 * far3.z);
                float sHit = 0.0;
                int traceSteps = styleB.z > 100.0 ? 24 : 12;
                [loop] for (int st = 1; st <= traceSteps; ++st) {
                    float sNow = sMax * (1.0 - float(st) / float(traceSteps));
                    float eNow = sNow * rise - BlanketTopAt(surfPos.xy + viewDir.xy * sNow,
                                                            surfPos.z, depth);
                    if (eNow <= 0.0) {
                        float sIn = sNow, sOut = sPrev, eIn = eNow, eOut = ePrev;
                        [unroll] for (int hb = 0; hb < 4; ++hb) {
                            float sMid = 0.5 * (sIn + sOut);
                            float eMid = sMid * rise - BlanketTopAt(surfPos.xy + viewDir.xy * sMid,
                                                                    surfPos.z, depth);
                            if (eMid <= 0.0) {
                                sIn = sMid;
                                eIn = eMid;
                            } else {
                                sOut = sMid;
                                eOut = eMid;
                            }
                        }
                        sHit = lerp(sIn, sOut, saturate(eIn / min(eIn - eOut, -1e-4)));
                        break;
                    }
                    sPrev = sNow;
                    ePrev = eNow;
                }
                trailPos = float3(surfPos.xy + viewDir.xy * sHit, surfPos.z);
                float3 sun = normalize(sunDir.xyz);
                float sunAcross = length(sun.xy);
                if (sun.z > 0.02 && sunAcross > 1e-3) {
                    float2 toSun = sun.xy / sunAcross;
                    float slope = sun.z / sunAcross;
                    float hHit = sHit * rise;
                    float steps[4] = {2.0, 4.5, 8.5, 14.0};
                    [unroll] for (int k2 = 0; k2 < 4; ++k2) {
                        float hq = BlanketTopAt(trailPos.xy + toSun * steps[k2], surfPos.z, depth);
                        rimOcc = max(rimOcc, hq - (hHit + steps[k2] * slope));
                    }
                }
            }
        }
    }
    float3 trailHere = trailAtSurf;
    if (!haveSurf || any(trailPos.xy != surfPos.xy))
        trailHere = TrailAt(trailPos);
    float3 trail = trailHere * upMask;
    float tread = trail.x;
    // Spatial refill breakup as aging footprints drift shut in snowfall/wind.
    if (tread > 0.001 && tread < 0.99) {
        float refillFrac = 1.0 - tread;
        float pocket = ValueNoise3(float3(trailPos.xy * 0.06, 17.3));
        tread = saturate(tread * (1.0 + 0.18 * pocket) - 0.14 * refillFrac * (1.0 - pocket));
    }
    float lumps = (trail.y > 0.0) ? Fbm3(float3(surfPos.xy * 0.09, 21.0)) : 0.5;
    float churn = trail.y;
    float churnGaps = 1.0 - 0.35 * churn * smoothstep(0.35, 0.65, 1.0 - lumps);

    float depthHere = BlanketDepth(preset, amount) * upMask * open * (1.0 - 0.6 * tread);
    float solid = smoothstep(0.5, 2.0, depthHere) * churnGaps;

    float soleZ;
    float inHero = HeroFootprint(surfPos, soleZ);
    float buried = 0.0;
    if (inHero > 0.001) {
        float3 soles = float3(surfPos.xy, soleZ);
        float grounded = 1.0 - smoothstep(6.0, 20.0, soleZ - SampleFloorBelowSmooth(soles));
        float feetDepth = BlanketDepth(preset, amount) * SkyOpenAt(uv, soleZ) * grounded *
                          (1.0 - 0.6 * trailHere.x);
        float a = surfPos.z - soleZ;
        float w = max(1.0, 1.5 * footprint);
        buried = (1.0 - smoothstep(feetDepth - w, feetDepth + w, a)) *
                 smoothstep(0.5, 2.0, feetDepth);
    }
    float groundAtSoles = 1.0 - smoothstep(1.5, 4.0, surfPos.z - soleZ);
    float covOut = max(top, wall);
    float covIn = max(buried, top * groundAtSoles);
    float cov = lerp(covOut, covIn, inHero) * (1.0 - 0.25 * tread) * churnGaps;
    solid = max(lerp(solid, max(buried, solid * groundAtSoles), inHero), 0.0);

    float3 workingBase = baseColor;
    if (wallHalo > 0.01 && cov < 0.95 && inHero < 0.5) {
        float baseLuma = dot(baseColor, float3(0.2126, 0.7152, 0.0722));
        float haloGain = lerp(0.35, 1.05, saturate(pow(saturate(baseLuma / 0.32), 0.65)));
        float3 haloTint = sandy ? float3(0.76, 0.62, 0.42) : float3(0.88, 0.92, 0.98);
        workingBase = lerp(workingBase, lerp(workingBase, haloTint * haloGain, sandy ? 0.42 : 0.36),
                           wallHalo * (1.0 - cov) * 0.55);
    }
    if (max(cov, solid) <= 0.001) return workingBase;

    if (preset == 3)
        return lerp(workingBase, workingBase * 0.85, cov * 0.82);

    float3 coatAlbedo = thinColor.rgb;
    if (preset == 1 || preset == 2) coatAlbedo = float3(0.76, 0.62, 0.42);
    else if (preset == 6) coatAlbedo = float3(0.92, 0.94, 0.97);
    else if (preset == 4) coatAlbedo = float3(0.28, 0.26, 0.25);

    float linRef = max(cameraPos.w > 0.5 ? depth : 1.0 - depth, 1e-7);
    float3 colorAround = baseColor * 0.5;
    float aroundW = 0.5;
    [unroll] for (int k = 0; k < 12; ++k) {
        float ang = k * 0.5235988 + (k & 1) * 0.26;
        float rad = (k & 1) ? 16.0 : 8.0;
        float2 off = float2(cos(ang), sin(ang)) * rad;
        float2 offPx = floor(off + 0.5);
        float dTap = ReadDepthPx(px + offPx);
        float miss = max(abs(dTap - (depth + dot(offPx, depthPlane.xy))) - depthPlane.z - 2.5e-6,
                         0.0) / linRef;
        float w = IsSky(dTap) ? 0.0 : 1.0 - smoothstep(0.002, 0.006, miss);
        colorAround += sceneColor.SampleLevel(linearClamp, (px + 0.5 + offPx) * screenInfo.zw, 0).rgb * w;
        aroundW += w;
    }
    colorAround /= aroundW;
    float lumaAround = dot(colorAround, float3(0.2126, 0.7152, 0.0722));
    float light = lerp(0.3, 1.08, saturate(pow(saturate(lumaAround / 0.32), 0.65)));
    float3 chroma = clamp(colorAround / max(lumaAround, 1e-3), 0.0, 2.0);
    float3 lightTint = lerp(float3(1.0, 1.0, 1.0), chroma, 0.3);

    float2 wdir = windDir;
    float2 perp = float2(-wdir.y, wdir.x);
    float shadeMul = 1.0;
    float3 add = float3(0.0, 0.0, 0.0);

    // MIT PR #243 BankedDriftNormal + FloorWallGradient + DriftWindRipples shading.
    float3 coatNormal = bankWeight > 0.02
        ? BankedDriftNormal(surfNormal, wd.outDir, wd.hNorm, wd.corner, bankWeight, sandy)
        : normalize(lerp(surfNormal, float3(0.0, 0.0, 1.0),
                         cov * (surfNormal.z > 0.5 ? 0.45 : 0.10)));
    [branch] if (floorBank > 0.04 && surfNormal.z >= 0.60) {
        float3 wg = FloorWallGradient(surfPos + float3(0.0, 0.0, 8.0));
        if (wg.z > 0.02) {
            float tiltMag = smoothstep(0.15, 0.95, floorBank) * wg.z * (sandy ? 0.46 : 0.54);
            coatNormal = normalize(coatNormal + float3(wg.xy * tiltMag, 0.0));
        }
    }
    if (preset == 6 || sandy) {
        float2 ripLean = DriftWindRipples(surfPos, wdir, sandy, footprint) *
                         saturate(max(upMask, bankWeight) * (0.55 + 0.65 * max(floorBank, bankWeight)));
        coatNormal = normalize(coatNormal + float3(ripLean, 0.0));
    }
    {
        float3 sun = normalize(sunDir.xyz);
        float flatSun = max(dot(surfNormal, sun), 0.15);
        float bankSun = saturate(dot(coatNormal, sun));
        float skyLift = 0.72 + 0.28 * saturate(coatNormal.z);
        float bankRel = clamp(bankSun / flatSun, 0.55, 1.55);
        float bankShade = lerp(skyLift, bankRel,
                               smoothstep(0.35, 0.85, light) * saturate(sun.z * 3.0) * 0.7);
        shadeMul *= lerp(1.0, bankShade, saturate(max(bankWeight, floorBank * 0.65)));
        if (!sandy && bankWeight > 0.05) {
            float crestLip = smoothstep(0.55, 0.88, wd.hNorm) *
                             (1.0 - smoothstep(0.88, 1.0, wd.hNorm));
            shadeMul += 0.08 * bankSun * crestLip * bankWeight;
        }
        float crease = max(bankWeight * (1.0 - smoothstep(0.0, 0.35, wd.hNorm)),
                           smoothstep(0.65, 1.0, floorBank));
        if (crease > 0.01) {
            float3 creaseTint = sandy ? float3(0.96, 0.91, 0.83) : float3(0.88, 0.93, 1.02);
            coatAlbedo *= lerp(float3(1.0, 1.0, 1.0), creaseTint, crease * 0.40);
            coatAlbedo *= 1.0 - (sandy ? 0.14 : 0.09) * wd.corner * crease;
        }
    }

    if (preset == 6) {
        // Procedural snow micro-relief grain and view-dependent crystal sparkle (footprint-faded).
        float grain = ValueNoise3(float3(surfPos.xy * 0.02, 1.0));
        float fineRelief = (Fbm3(float3(surfPos.xy * 0.14, 5.7)) - 0.5) * 0.08 *
                           (1.0 - saturate(footprint / 3.5));
        shadeMul *= (0.95 + 0.1 * grain + fineRelief);
        lightTint *= lerp(float3(0.86, 0.92, 1.06), float3(1.0, 1.0, 1.0), saturate(light));
        float sparkleFade = (1.0 - saturate((footprint - 0.10) / 0.85)) * upMask * saturate(light);
        if (sparkleFade > 0.01) {
            float3 cell = floor(surfPos * 0.42);
            float3 h = frac(sin(float3(dot(cell, float3(127.1, 311.7, 74.7)),
                                       dot(cell, float3(269.5, 183.3, 246.1)),
                                       dot(cell, float3(113.5, 271.9, 124.6)))) * 43758.5453);
            float3 flakeN = normalize(coatNormal + (h - 0.5) * 0.85);
            float3 hv = normalize(sunDir.xyz) + viewDir;
            float hvLen = length(hv);
            float3 halfV = hvLen > 1e-4 ? (hv / hvLen) : float3(0.0, 0.0, 1.0);
            float glint = pow(saturate(dot(flakeN, halfV)), 64.0) * step(0.84, h.z);
            add += float3(0.92, 0.96, 1.05) * glint * sparkleFade * 0.65;
        }
    } else if (sandy) {
        float warp = Fbm3(float3(surfPos.xy * 0.008, 2.0)) * 9.0;
        float p1 = dot(surfPos.xy, wdir) / 5.5 + warp;
        float p2 = dot(surfPos.xy, normalize(wdir + perp * 0.35)) / 7.3 + warp * 0.6;
        float wave = 0.6 * sin(6.2831853 * p1 + 0.5 * sin(6.2831853 * p1)) +
                     0.4 * sin(6.2831853 * p2);
        float sunAlong = dot(normalize(sunDir.xy + 1e-4), wdir);
        float ripple = (1.0 - saturate((footprint - 0.15) / 0.45)) *
                       smoothstep(0.3, 0.65, Fbm3(float3(surfPos.xy * 0.006, 9.0)));
        shadeMul *= 1.0 + 0.04 * wave * sunAlong * ripple * upMask +
                    0.1 * (Fbm3(float3(surfPos.xy * 0.015, 4.0)) - 0.5);
    } else if (preset == 4) {
        float fleck = RoundSpeck(surfPos, 5.0, 0.25, footprint, 29.0);
        shadeMul *= lerp(1.0, 0.6, fleck) * (0.9 + 0.2 * Fbm3(float3(surfPos.xy * 0.02, 6.0)));
    }

    if ((preset == 6 || sandy) && upMask > 0.0 && OnMap(uv)) {
        float speed = length(localAir.xy);
        float gust = saturate((speed - 120.0) / 380.0);
        if (gust > 0.01) {
            float travel = windTime.z * coatingInfo.z * 0.9 * 0.006;
            float3 q = float3(dot(surfPos.xy, wdir) * 0.006 - travel,
                              dot(surfPos.xy, perp) * 0.02, windTime.z * 0.4);
            float streak = smoothstep(0.5, 0.8, Fbm3(q));
            float lee = smoothstep(1.3, 1.8, lerp(1.0, DriftAt(MapUV(surfPos.xy - wdir * 25.0)),
                                                    DriftShaping()));
            add += coatAlbedo * light * streak * gust * (0.18 + 0.14 * lee) * upMask;
        }
    }

    float blanket = BlanketDepth(preset, amount) * upMask * open * slopeTaper;
    if (blanket > 0.3 && (trail.x > 0.001 || trail.z > 0.001)) {
        float e = max(1.5, footprint / max(viewDir.z, 0.15));
        float3 hxp = TrailAt(trailPos + float3(e, 0.0, 0.0));
        float3 hxm = TrailAt(trailPos - float3(e, 0.0, 0.0));
        float3 hyp = TrailAt(trailPos + float3(0.0, e, 0.0));
        float3 hym = TrailAt(trailPos - float3(0.0, e, 0.0));
        float hx = ((-0.6 * hxp.x + 0.25 * hxp.z) - (-0.6 * hxm.x + 0.25 * hxm.z)) * blanket;
        float hy = ((-0.6 * hyp.x + 0.25 * hyp.z) - (-0.6 * hym.x + 0.25 * hym.z)) * blanket;
        float3 n = normalize(surfNormal + float3(-hx, -hy, 0.0) / (2.0 * e));
        float3 sun = normalize(sunDir.xyz);
        float flatLit = max(dot(surfNormal, sun), 0.15);
        float sunFrac = smoothstep(0.45, 0.9, light);
        float relief = clamp(saturate(dot(n, sun)) / flatLit, 0.35, 1.6);
        float grazeEase = smoothstep(0.08, 0.3, viewDir.z);
        shadeMul *= lerp(1.0, relief, 0.8 * sunFrac * grazeEase);
        float shadowed = smoothstep(0.0, 1.5, rimOcc) * sunFrac * grazeEase;
        shadeMul *= lerp(1.0, 0.62, shadowed);
        lightTint *= lerp(float3(1.0, 1.0, 1.0), float3(0.9, 0.95, 1.06), shadowed);
    }
    float3 coated = coatAlbedo * light * lightTint * shadeMul + add;
    float rim = saturate(tread * (1.0 - tread) * 4.0) * (1.0 - tread);
    coated *= lerp(1.0, (preset == 6) ? 0.9 : 0.92, tread) * (1.0 + 0.08 * rim) *
              (1.0 + churn * (lumps - 0.5) * 0.25);
    return lerp(workingBase, coated, saturate(max(cov * 0.9, solid)));
#endif
}

float SampleVolumeAt(float3 q, float floorZ, bool noisy, out float3 outTint, out float outLoad) {
    outTint = thinColor.rgb;
    outLoad = 0.0;

    float2 uv = MapUV(q.xy);
    if (!OnMap(uv)) return 0.0;

    int preset = int(styleA.x + 0.5);
    float4 air = WindAt(q);
    bool solidInterior = preset > 0 && air.w > 0.65;

    float intensity = styleA.y;
    float ceilH = max(styleA.z, 24.0);
    float densScale = styleA.w;
    float wisps = styleB.x;

    float h = q.z - floorZ;
    float sigma = 0.0;
    float3 tintAccum = float3(0.0, 0.0, 0.0);
    float tintWeight = 0.0;

    if (!solidInterior && h >= -18.0 && h <= ceilH * kVolumeTop) {
        float carried = max(air.z, 0.0);
        float open = SampleOpenness(uv);
        bool clearIndoors = qualityInfo.y > 0.5;
        float roofAllow = clearIndoors ? smoothstep(0.08, 0.55, open) : lerp(0.18, 1.0, open);

        if (preset == 3) {
            float billow = noisy ? SampleGustNoise3D(q, air.xy, 420.0, 2.8) : 0.5;
            float topH = ceilH * lerp(0.65, 1.25, lerp(0.5, billow, wisps));
            float hNorm = saturate(h / max(topH, 8.0));
            float profile = (1.0 - smoothstep(0.62, 1.0, hNorm)) * smoothstep(-16.0, 6.0, h);
            float baseFog = saturate(0.45 + carried * 0.75);
            float gIndoor = clearIndoors ? smoothstep(0.08, 0.55, open) : lerp(0.45, 1.0, open);
            float gSigma = baseFog * profile * intensity * densScale * 0.011 * gIndoor;
            if (gSigma > 1e-5) {
                sigma += gSigma;
                float3 col = lerp(thinColor.rgb, denseColor.rgb, saturate(baseFog * (1.0 - hNorm * 0.4)));
                tintAccum += col * gSigma;
                tintWeight += gSigma;
                outLoad = max(outLoad, baseFog);
            }
        } else {
            float load = carried * 1.35;
            if (load > 0.005) {
                float d = min(load, 2.6);
                float n = noisy ? SampleGustNoise3D(q, air.xy, 520.0, 2.0) : 0.5;
                float hb = h - (n - 0.5) * ceilH * 0.55 * wisps;
                float lift = min(d, 1.5) * ceilH * 0.28;
                float core = 1.0 - smoothstep(0.0, ceilH * 0.85, max(hb - lift, 0.0));
                float back = pow(1.0 - saturate(hb / ceilH), 2.0) * min(d, 1.5);
                float topFade = 1.0 - smoothstep(ceilH * 0.95, ceilH * (kVolumeTop - 0.05), h);
                core *= topFade;
                float erode = (1.0 - n) * 1.45 * wisps;
                float shape = saturate(saturate(core - erode * core * 0.65) +
                                       saturate(0.32 - (1.0 - n) * 0.55 * wisps) * back);
                float baseExt = (preset == 1) ? 0.0085 :
                                (preset == 2) ? 0.0038 :
                                (preset == 4) ? 0.0068 :
                                (preset == 6) ? 0.0072 : 0.0032;
                float gSigma = shape * baseExt * intensity * densScale * roofAllow *
                               smoothstep(-18.0, 4.0, h);
                if (gSigma > 1e-5) {
                    sigma += gSigma;
                    float ramp = saturate(d * 0.55);
                    float3 col = lerp(thinColor.rgb, denseColor.rgb, ramp);
                    tintAccum += col * gSigma;
                    tintWeight += gSigma;
                    outLoad = max(outLoad, d);
                }
            }
        }
    }

#if ENV_PLUMES
    if (!solidInterior && sunColor.w > 0.5) {
        int eCount = min(int(styleB.w + 0.5), EMITTERS);
        [loop] for (int i = 0; i < eCount; ++i) {
            float aw = emitters[i].coneHeightActive.w;
            if (aw <= 0.001) continue;
            float hMin = emitters[i].coneHeightActive.y;
            float hMax = emitters[i].coneHeightActive.z;
            if (h < hMin - 24.0 || h > hMax + 48.0) continue;

            float3 rel = q - emitters[i].posRadius.xyz;
            float r = max(emitters[i].posRadius.w, 24.0);
            float dist = length(rel);
            if (dist > r * 3.2) continue;

            float3 eDir = emitters[i].dirSpeed.xyz;
            float dLen = length(eDir);
            eDir = dLen > 0.001 ? (eDir / dLen) : float3(1.0, 0.0, 0.0);

            float along = dot(rel, eDir);
            float coneCos = emitters[i].coneHeightActive.x;
            float coneMask = 1.0;
            if (coneCos > -0.95 && dist > 1.0) {
                float align = along / dist;
                coneMask = smoothstep(coneCos - 0.22, coneCos + 0.16, align);
            }
            float core = 1.0 - smoothstep(r * 0.18, r * 0.72, dist);
            float plumeReach = exp(-(dist * dist) / (r * r * 2.4));
            float vBand = smoothstep(hMin - 16.0, hMin + 16.0, h) *
                          (1.0 - smoothstep(hMax - 24.0, hMax + 24.0, h));

            float scroll = emitters[i].dirSpeed.w * 0.14;
            float2 windDrift = (preset > 0) ? air.xy : float2(0.0, 0.0);
            float n3 = noisy ? SampleGustNoise3D(q - eDir * windTime.z * scroll, windDrift, 310.0, 1.6) : 0.55;
            float plume = max(core, plumeReach * coneMask) * vBand * lerp(0.55, 1.35, n3);
            float eSigma = plume * emitters[i].colorDensity.w * aw * densScale * 0.014;
            if (eSigma > 1e-5) {
                sigma += eSigma;
                tintAccum += emitters[i].colorDensity.rgb * eSigma;
                tintWeight += eSigma;
                outLoad = max(outLoad, plume * 1.8);
            }
        }
    }

    int fvCount = min(int(fogInfo.x + 0.5), FOG_VOLUMES);
    [loop] for (int fi = 0; fi < fvCount; ++fi) {
        float fvDens = fogVolumes[fi].axisXDensity.w;
        if (fvDens <= 1e-4) continue;
        float3 rel = q - fogVolumes[fi].centerShape.xyz;
        float boundR = fogVolumes[fi].halfExtentsPad.w;
        if (dot(rel, rel) > boundR * boundR) continue;

        float3 local = float3(
            dot(rel, fogVolumes[fi].axisXDensity.xyz),
            dot(rel, fogVolumes[fi].axisYEdge.xyz),
            dot(rel, fogVolumes[fi].axisZHeight.xyz));
        float3 he = max(fogVolumes[fi].halfExtentsPad.xyz, float3(1.0, 1.0, 1.0));
        float minExt = min(he.x, min(he.y, he.z));
        float signedDist;
        if (fogVolumes[fi].centerShape.w > 0.5) {
            float3 n = local / he;
            signedDist = (length(n) - 1.0) * minExt;
        } else {
            float3 bq = abs(local) - he;
            signedDist = length(max(bq, 0.0)) + min(max(bq.x, max(bq.y, bq.z)), 0.0);
        }
        if (signedDist >= 0.0) continue;

        float feather = max(saturate(fogVolumes[fi].axisYEdge.w) * minExt, 1e-3);
        float edgeW = smoothstep(0.0, feather, -signedDist);
        float hf = saturate(fogVolumes[fi].axisZHeight.w);
        float hNorm = saturate((local.z + he.z) / (2.0 * he.z));
        float heightW = hf > 0.0 ? exp(-hf * 4.0 * hNorm) : 1.0;

        float n3 = noisy ? SampleGustNoise3D(q, float2(0.0, 0.0), 420.0, 0.6) : 0.5;
        float wispMod = lerp(0.85, 1.15, n3);
        float fSigma = fvDens * edgeW * heightW * wispMod * densScale * 0.012;
        if (fSigma > 1e-5) {
            sigma += fSigma;
            tintAccum += fogVolumes[fi].colorPad.rgb * fSigma;
            tintWeight += fSigma;
            outLoad = max(outLoad, saturate(fvDens * edgeW * heightW));
        }
    }
#endif

    if (tintWeight > 1e-6) {
        outTint = tintAccum / tintWeight;
    }
    return sigma;
}

static const uint kSunSlices = 32;

float SunSliceCoord(float h) {
    float u = saturate((h + 18.0) / (volumeBounds.z + 18.0));
    return (u * (kSunSlices - 1) + 0.5) / kSunSlices;
}

float SunOpticalDepth(float2 uv, float h) {
    if (!OnMap(uv) || h > volumeBounds.z) return 0.0;
    return sunBake.SampleLevel(linearClamp, float3(uv, SunSliceCoord(h)), 0);
}

[numthreads(8, 8, 1)]
void BakeSunCS(uint3 id : SV_DispatchThreadID) {
    uint w, h, d;
    sunBakeOut.GetDimensions(w, h, d);
    if (id.x >= w || id.y >= h || id.z >= d) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(w, h);
    float2 xy = gridWindow.xy + uv / gridWindow.zw;
    float height = lerp(-18.0, volumeBounds.z, float(id.z) / float(d - 1));
    float3 q = float3(xy, height);
    float3 sun = normalize(sunDir.xyz);
    float dsSun = 24.0 / max(sun.z, 0.35);
    float tau = 0.0;
    [unroll] for (int k = 0; k < 3; ++k) {
        float3 tint;
        float load;
        tau += SampleVolumeAt(q + sun * dsSun * (k + 0.5), 0.0, false, tint, load);
    }
    sunBakeOut[id] = tau;
}

static const float kKickLife = 2.0;
static const float kKickTop = 44.0;
static const float kKickLean = 1.2;
static const float kKickCover = 0.85;
static const float kKickDepth = 36.0;
static const int kKickCells = 64;
static const int kKickFarCells = 8;
static const float kKickStride = 28.0;
static const float kKickFarStride = 220.0;

float KickAge(float2 xy) {
    float2 uv = (xy - TrailOrigin(gCamPos)) / kTrailSpan;
    if (any(uv <= 0.0) || any(uv >= 1.0))
        return 1e9;
    return windTime.z - kickMap.SampleLevel(linearClamp, float2(uv.x, 1.0 - uv.y), 0);
}

float KickNearAge(float2 xy, bool wide) {
    float2 uv = (xy - TrailOrigin(gCamPos)) / kTrailSpan;
    if (any(uv <= 0.0) || any(uv >= 1.0))
        return 1e9;
    int cells = wide ? kKickFarCells : kKickCells;
    int3 c = int3(clamp(int2(float2(uv.x, 1.0 - uv.y) * cells), 0, cells - 1), 0);
    return windTime.z - (wide ? kickFar.Load(c) : kickNear.Load(c));
}

float KickPoolPS(FullscreenVSOut i) : SV_Target {
    int cell = int(kTrailTexels) / kKickCells;
    int2 first = int2(i.pos.xy) * cell - cell;
    float latest = -1.0e30;
    [loop] for (int y = 0; y < 3 * cell; y += 2) {
        [loop] for (int x = 0; x < 3 * cell; x += 2) {
            float4 g = kickMap.GatherRed(linearClamp, (float2(first + int2(x, y)) + 1.0) / kTrailTexels);
            latest = max(latest, max(max(g.x, g.y), max(g.z, g.w)));
        }
    }
    return latest;
}

float KickFarPS(FullscreenVSOut i) : SV_Target {
    int cell = kKickCells / kKickFarCells;
    int2 first = int2(i.pos.xy) * cell - cell;
    float latest = -1.0e30;
    [loop] for (int y = 0; y < 3 * cell; ++y) {
        [loop] for (int x = 0; x < 3 * cell; ++x)
            latest = max(latest, kickNear.Load(int3(clamp(first + int2(x, y), 0, kKickCells - 1), 0)));
    }
    return latest;
}

float4 KickUp(float3 rayDir, float hitDist, bool sky, int preset, float2 px) {
    float4 none = float4(0.0, 0.0, 0.0, 0.0);
    float coat = styleB.y * coatingInfo.x;
    bool splash = wetInfo.z > 0.5;
    if (!splash &&
        (trailInfo.x < 1.5 || !(preset == 6 || preset == 1 || preset == 2) || coat <= 0.001))
        return none;
    float2 wind = windTime.xy * 0.5;
    wind *= min(1.0, 30.0 / max(length(wind), 1e-3));
    float2 drift = wind * (0.5 * kKickLean);
    float across = max(length(rayDir.xy), 0.02);
    float tEnd = min(hitDist, 1500.0);
    float farStep = kKickFarStride / across;
    bool anyNear = false;
    [loop] for (int f = 0; f < 8; ++f) {
        float t = min(f * farStep, tEnd);
        if (KickNearAge((gCamPos + rayDir * t).xy - drift, true) < kKickLife) {
            anyNear = true;
            break;
        }
        if (t >= tEnd)
            break;
    }
    if (!anyNear)
        return none;
    float3 pRef = gCamPos + rayDir * (sky ? 48.0 : max(hitDist - 8.0, 0.0));
    float floorRef = SampleFloorBelowSmooth(pRef);
    float zLo = floorRef - 8.0, zHi = floorRef + kKickTop + 8.0;
    float t0 = 0.0, t1 = tEnd;
    if (abs(rayDir.z) > 1e-4) {
        float ta = (zLo - gCamPos.z) / rayDir.z, tb = (zHi - gCamPos.z) / rayDir.z;
        t0 = max(t0, min(ta, tb));
        t1 = min(t1, max(ta, tb));
    } else if (gCamPos.z < zLo || gCamPos.z > zHi) {
        return none;
    }
    if (t1 - t0 < 0.5)
        return none;
    float stride = kKickStride / across;
    float tA = 1e9, tB = -1e9;
    float tWalk = t0;
    bool maybe = false;
    int since = 4;
    [loop] for (int j = 0; j < 40; ++j) {
        float2 at = (gCamPos + rayDir * tWalk).xy - drift;
        bool last = tWalk >= t1;
        if (since >= 4 || !maybe) {
            maybe = KickNearAge(at, true) < kKickLife;
            since = 0;
        }
        if (!maybe) {
            tWalk += farStep;
        } else {
            if (KickNearAge(at, false) < kKickLife) {
                tA = min(tA, tWalk);
                tB = max(tB, tWalk);
            }
            tWalk += stride;
            ++since;
        }
        if (last)
            break;
        tWalk = min(tWalk, t1);
    }
    if (tB < tA)
        return none;
    tA = max(tA - stride, t0);
    tB = min(tB + stride, t1);
    if (tB - tA < 0.5)
        return none;

    float3 albedo = splash ? float3(0.66, 0.74, 0.82)
                  : (preset == 6) ? float3(0.95, 0.96, 0.98) : float3(0.78, 0.65, 0.46);
    float3 pMid = gCamPos + rayDir * (0.5 * (tA + tB));
    float3 lightCol = (ambientColor.rgb * 1.25 + sunColor.rgb * 0.55) *
                      RoofShadowAt(MapUV(pMid.xy), pMid.z);
    float floorA = SampleFloorBelowSmooth(gCamPos + rayDir * tA);
    float floorB = SampleFloorBelowSmooth(gCamPos + rayDir * tB);
    float strength = splash ? 0.06 * saturate(wetInfo.x)
                            : 0.11 * styleA.y * saturate(coat * 3.0);
    float tau = 0.0, inside = 0.0;
    bool fine = styleB.z > 100.0;
    int kMax = fine ? 48 : 24;
    float dt = max(fine ? 2.0 : 4.0, (tB - tA) / kMax);
    float tGrid = (floor(tA / dt) + Hash3(float3(px, 47.3))) * dt;
    [loop] for (int k = 0; k <= kMax; ++k) {
        float t = tGrid + k * dt;
        if (t >= tB)
            break;
        float3 q = gCamPos + rayDir * t;
        float h = q.z - lerp(floorA, floorB, saturate((t - tA) / (tB - tA)));
        float age = KickAge(q.xy - wind * (kKickLean * saturate(h / (kKickTop + 6.0))));
        if (age < 0.0 || age >= kKickLife)
            continue;
        float top = 6.0 + kKickTop * sqrt(age / kKickLife);
        float shape = smoothstep(-2.0, 3.0, h) * (1.0 - smoothstep(top * 0.45, top, h));
        if (shape <= 0.0)
            continue;
        float n = gustNoise3D.SampleLevel(linearWrap, float3(q.xy / 72.0, q.z / 44.0 + windTime.z * 0.6), 0);
        float billow = lerp(0.3, 1.0, smoothstep(0.2, 0.7, n));
        float fade = (1.0 - smoothstep(0.25 * kKickLife, kKickLife, age)) *
                     (1.0 - smoothstep(1100.0, 1500.0, t)) * smoothstep(16.0, 96.0, t);
        tau += shape * exp(-age * 1.1) * fade * billow * strength * dt;
        inside += shape * fade * dt;
    }
    tau *= kKickDepth / max(inside, kKickDepth);
    float cover = kKickCover * (1.0 - exp(-tau / kKickCover));
    return float4(albedo * lightCol * cover, cover);
}

float4 MarchRay(float2 px, float3 rayDir, float hitDist, float stepScale) {
    float maxDist = windTime.w;
    int steps = clamp(int(styleB.z * stepScale + 0.5), 16, 128);
    float jitter = Hash3(float3(px, 91.7));
    float3 sun = normalize(sunDir.xyz);
    float phase = 0.45 + 0.55 * saturate(PhaseHG(dot(rayDir, sun), 0.52) * 3.2);
    float reach = max(max(styleA.z, 32.0) * kVolumeTop, volumeBounds.z);
    float climb = max(abs(rayDir.z), 0.02);

    float3 scatter = float3(0.0, 0.0, 0.0);
    float trans = 1.0;
    float t = 12.0;

    float tEnd = hitDist;
    float2 boxLo = gridWindow.xy;
    float2 boxHi = gridWindow.xy + 1.0 / gridWindow.zw;
    [unroll] for (int a = 0; a < 2; ++a) {
        if (abs(rayDir[a]) > 1e-6) {
            float tLo = (boxLo[a] - gCamPos[a]) / rayDir[a];
            float tHi = (boxHi[a] - gCamPos[a]) / rayDir[a];
            t = max(t, min(tLo, tHi));
            tEnd = min(tEnd, max(tLo, tHi));
        } else if (gCamPos[a] < boxLo[a] || gCamPos[a] > boxHi[a]) {
            tEnd = -1.0;
        }
    }
    if (abs(rayDir.z) > 1e-6) {
        float tLo = (volumeBounds.x - gCamPos.z) / rayDir.z;
        float tHi = (volumeBounds.y - gCamPos.z) / rayDir.z;
        t = max(t, min(tLo, tHi));
        tEnd = min(tEnd, max(tLo, tHi));
    } else if (gCamPos.z < volumeBounds.x || gCamPos.z > volumeBounds.y) {
        tEnd = -1.0;
    }
    t = max(t, 12.0);

    float growth = 0.0;
    {
        float span = tEnd - t;
        float n = float(steps);
        if (span > 6.0 * n) {
            float lo = 0.0, hi = 0.35;
            [unroll] for (int it = 0; it < 12; ++it) {
                float g = 0.5 * (lo + hi);
                float covered = (t + 6.0 / g) * (pow(1.0 + g, n) - 1.0);
                if (covered < span) lo = g; else hi = g;
            }
            growth = hi;
        }
    }

    [loop] for (int s = 0; s < steps && t < tEnd; ++s) {
        float3 p = gCamPos + rayDir * t;
        bool hasFloor;
        float floorHere = SampleFloorBelow(p, hasFloor);
        float over = p.z - floorHere;
        float above = over - reach;

        float dt = clamp(6.0 + t * growth, 6.0, 400.0);
        if (over < reach * 2.0) {
            dt = min(dt, max((max(above, 0.0) + reach * 0.12) / climb, 4.0));
        }
        if (above > 0.0 && rayDir.z < -0.02) {
            dt = max(dt, min(above / max(-rayDir.z, 0.05) * 0.55, 200.0));
        }
        dt = max(dt, (tEnd - t) / float(steps - s));
        dt = min(dt, tEnd - t);
        if (dt <= 0.25) break;

        float3 q = gCamPos + rayDir * (t + dt * jitter);
        t += dt;

        float3 albedo;
        float load;
        float sigma = SampleVolumeAt(q, floorHere, true, albedo, load);
        float distFade = 1.0 - smoothstep(maxDist * 0.85, maxDist, t);
        sigma *= distFade;
#if ENV_PLUMES
        float3 beamScatter = float3(0.0, 0.0, 0.0);
        if (fogInfo.z > 0.5) {
            int bhCount = min(int(fogInfo.y + 0.5), FOG_LIGHTS);
            [loop] for (int bi = 0; bi < bhCount; ++bi) {
                float bhInt = fogLights[bi].hazeParams.y;
                if (bhInt <= 1e-4) continue;
                float3 fromL = q - fogLights[bi].posRadius.xyz;
                float lDist = length(fromL);
                float lRad = max(fogLights[bi].posRadius.w, 16.0);
                if (lDist >= lRad || lDist < 4.0) continue;
                float3 lToQ = fromL / lDist;
                float coneMask = 1.0;
                if (fogLights[bi].dirCosOuter.w > -0.99) {
                    float cAng = dot(lToQ, normalize(fogLights[bi].dirCosOuter.xyz));
                    float cOut = fogLights[bi].dirCosOuter.w;
                    float cIn = max(fogLights[bi].hazeParams.x, cOut + 1e-4);
                    coneMask = smoothstep(cOut, cIn, cAng);
                }
                if (coneMask <= 1e-4) continue;
                float fallExp = max(fogLights[bi].hazeParams.w, 0.2);
                float radial = pow(saturate(1.0 - lDist / lRad), fallExp);
                float phaseB = 0.25 + 0.75 * saturate(PhaseHG(dot(rayDir, -lToQ), fogLights[bi].hazeParams.z) * 2.2);
                float beamSigma = bhInt * 0.0022 * coneMask * radial * distFade;
                beamScatter += fogLights[bi].colorIntensity.rgb * fogLights[bi].colorIntensity.w *
                               beamSigma * phaseB * dt;
            }
            if (max(beamScatter.r, max(beamScatter.g, beamScatter.b)) > 1e-6) {
                scatter += trans * beamScatter;
            }
        }
#endif
        if (sigma <= 1e-5) continue;

        float2 quv = MapUV(q.xy);
        float roofShadow = RoofShadowAt(quv, q.z);

        float dsSun = 24.0 / max(sun.z, 0.35);
        float tauSun = SunOpticalDepth(quv, q.z - floorHere);
        float sunTrans = exp(-tauSun * dsSun * 0.65);

        float3 light = ambientColor.rgb * lerp(0.55, 1.0, roofShadow) +
                       sunColor.rgb * phase * sunTrans * roofShadow;
#if ENV_PLUMES
        int flCount = min(int(fogInfo.y + 0.5), FOG_LIGHTS);
        [loop] for (int li = 0; li < flCount; ++li) {
            float3 toLight = fogLights[li].posRadius.xyz - q;
            float lDist = length(toLight);
            float lRad = max(fogLights[li].posRadius.w, 16.0);
            if (lDist < lRad) {
                float fall = 1.0 - smoothstep(0.0, lRad, lDist);
                float atten = fall * fall;
                float3 lDir = toLight / max(lDist, 1e-3);
                float lPhase = 0.55 + 0.45 * saturate(PhaseHG(dot(rayDir, lDir), 0.45) * 2.5);
                light += fogLights[li].colorIntensity.rgb * fogLights[li].colorIntensity.w *
                         atten * lPhase * 0.65;
            }
        }
#endif
        float alpha = 1.0 - exp(-sigma * dt);
        scatter += trans * alpha * albedo * light;
        trans *= (1.0 - alpha);
        if (trans < 0.015) break;
    }

    return float4(scatter, trans);
}

bool PlumesOn() {
#if ENV_PLUMES
    return (sunColor.w > 0.5 && styleB.w > 0.5) || (fogInfo.x > 0.5) || (fogInfo.z > 0.5);
#else
    return false;
#endif
}

float4 AirAlongRay(float2 px, float3 rayDir, float hitDist, bool sky, int preset,
                   float stepScale) {
    float4 m = ((preset == 0 || styleA.y <= 0.001) && !PlumesOn())
                   ? float4(0.0, 0.0, 0.0, 1.0)
                   : MarchRay(px, rayDir, hitDist, stepScale);
#if ENV_KICKUP
    if (sunDir.w > 0.5 || wetInfo.z > 0.5) {
        float4 kick = KickUp(rayDir, hitDist, sky, preset, px);
        m = float4(kick.rgb * m.a + m.rgb, (1.0 - kick.a) * m.a);
    }
#endif
    return m;
}

float LinearizeDepth(float d) {
    float nearZ = max(ambientColor.w, 1e-3);
    float farZ = max(thinColor.w, nearZ + 1.0);
    if (cameraPos.w > 0.5)
        return (nearZ * farZ) / max(nearZ + d * (farZ - nearZ), 1e-6);
    return (nearZ * farZ) / max(farZ - d * (farZ - nearZ), 1e-6);
}

float SymRelDepth(float zA, float zB) {
    return abs(zA - zB) / max(max(zA, zB), 1.0);
}

float ColorDistSq(float3 cA, float3 cB) {
    float lA = dot(cA, float3(0.2126, 0.7152, 0.0722));
    float lB = dot(cB, float3(0.2126, 0.7152, 0.0722));
    float3 tA = cA / (1.0 + max(lA, 0.0));
    float3 tB = cB / (1.0 + max(lB, 0.0));
    float dl = (lA / (1.0 + max(lA, 0.0))) - (lB / (1.0 + max(lB, 0.0)));
    float3 dc = tA - tB;
    return dl * dl + 0.65 * dot(dc, dc);
}

float EdgeActivity(float2 px, float depth, float2 dt, out float4 nb) {
    nb.x = ReadDepthPx(px - float2(dt.x, 0.0));
    nb.y = ReadDepthPx(px + float2(dt.x, 0.0));
    nb.z = ReadDepthPx(px - float2(0.0, dt.y));
    nb.w = ReadDepthPx(px + float2(0.0, dt.y));
    bool skyHere = IsSky(depth);
    bool skyBoundary = (IsSky(nb.x) != skyHere) || (IsSky(nb.y) != skyHere) ||
                       (IsSky(nb.z) != skyHere) || (IsSky(nb.w) != skyHere);
    float curvature = 0.0;
    if (skyBoundary) {
        curvature = 1.0;
    } else if (!skyHere) {
        float linRef = max(cameraPos.w > 0.5 ? depth : (1.0 - depth), 1e-6);
        float cx = abs(nb.x + nb.y - 2.0 * depth) / linRef;
        float cy = abs(nb.z + nb.w - 2.0 * depth) / linRef;
        curvature = max(cx, cy);
    }
    return smoothstep(0.012, 0.045, curvature);
}

bool UpsampleMarch(float2 px, float depth, float3 sceneHere, float edgeActivity,
                   out float4 result) {
    result = float4(0.0, 0.0, 0.0, 1.0);
    uint hw, hh;
    halfMarch.GetDimensions(hw, hh);
    float2 h = px * 0.5;
    int2 h0 = int2(floor(h));
    float2 f = h - float2(h0);
    bool skyHere = IsSky(depth);
    float zFull = skyHere ? 0.0 : LinearizeDepth(depth);
    bool colourGuided = qualityInfo.z > 0.5 && edgeActivity > 1e-3;
    float4 acc = float4(0.0, 0.0, 0.0, 0.0);
    float wsum = 0.0;
    [unroll] for (int k = 0; k < 4; ++k) {
        int2 o = int2(k & 1, k >> 1);
        int2 q = clamp(h0 + o, int2(0, 0), int2(hw, hh) - 1);
        float ds = ReadDepthPx(float2(q * 2));
        if (IsSky(ds) != skyHere) return false;
        float rel = skyHere ? 0.0 : abs(ds - depth) / max(depth, 1e-6);
        if (rel > netInfo.y) return false;
        float wb = (o.x ? f.x : 1.0 - f.x) * (o.y ? f.y : 1.0 - f.y) + 1e-4;
        float dz = skyHere ? 0.0 : SymRelDepth(zFull, LinearizeDepth(ds));
        float wz = exp(-dz * dz * 800.0);
        float wc = 1.0;
        if (colourGuided) {
            int2 tp = clamp(q * 2, int2(0, 0), int2(screenInfo.xy) - 1);
            float d2 = ColorDistSq(sceneHere, sceneColor.Load(int3(tp, 0)).rgb);
            wc = (edgeActivity > 0.25 && d2 > 0.045) ? 0.0
                                                     : lerp(1.0, exp(-d2 * 88.9), edgeActivity);
        }
        float w = wb * wz * wc;
        acc += halfMarch.Load(int3(q, 0)) * w;
        wsum += w;
    }
    // Every neighbour split away (or a NaN): march this pixel at full resolution.
    if (!(wsum >= 0.02)) return false;
    result = acc / wsum;
    return true;
}

float4 EnvCompositePS(FullscreenVSOut i) : SV_Target {
    float2 px = floor(i.pos.xy);
    int2 ipx = clamp(int2(px), int2(0, 0), int2(screenInfo.xy) - 1);
    float3 baseColor = sceneColor.Load(int3(ipx, 0)).rgb;
    float3 sceneHere = baseColor;
    if (!LoadView())
        return float4(baseColor, 1.0);

    int preset = int(styleA.x + 0.5);
    bool hasHaze = preset != 0 && styleA.y > 0.001;
    bool plumes = PlumesOn();
    if (!hasHaze && !plumes && wetInfo.x <= 0.0) {
        return float4(baseColor, 1.0);
    }

    float depth = ReadDepthPx(float2(ipx));
    bool sky = IsSky(depth);

    float farZ = cameraPos.w > 0.5 ? 1e-5 : (1.0 - 1e-5);
    float3 farWorld = WorldFromPixelDepth(px, farZ);
    float3 rayDir = normalize(farWorld - gCamPos);

    float maxDist = windTime.w;
    float hitDist = maxDist;
    float3 surfPos = gCamPos + rayDir * maxDist;
    if (!sky) {
        float2 at = DepthTexelCenter(px);
        float3 atPos = WorldFromPixelDepth(at, depth);
        surfPos = atPos;
        hitDist = min(length(surfPos - gCamPos), maxDist);
#if ENV_COAT_WET
        bool haveBaseNormal = false;
        float3 cachedBaseNormal = -rayDir;
#endif
#if ENV_COAT_SOLID || ENV_COAT_WET
        float2 suv = MapUV(atPos.xy);
        if (hasHaze && sunDir.w > 0.5 && styleB.y * coatingInfo.x > 0.001 &&
            (SkyOpenAt(suv, atPos.z) > 0.001 ||
             (OnMap(suv) &&
              (atPos.z - streetZMap.SampleLevel(linearClamp, suv, 0) < 64.0 ||
               SampleOpenness(suv) > 0.08)))) {
            float cavity;
            float3 depthPlane;
            float3 rawNormal = CoatingBaseNormal(at, depth, atPos, -rayDir, cavity, depthPlane);
#if ENV_COAT_WET
            cachedBaseNormal = rawNormal;
            haveBaseNormal = true;
#endif
            if (any(at != px)) {
                surfPos = SurfacePointAt(px, atPos, rawNormal);
                hitDist = min(length(surfPos - gCamPos), maxDist);
            }
            float3 surfNormal = rawNormal;
            float fz = surfPos.z, fxp = fz, fxm = fz, fyp = fz, fym = fz;
            [branch] if (surfNormal.z > 0.28) {
                fz = SampleFloorBelowSmooth(surfPos);
                fxp = fxm = fyp = fym = fz;
                [branch] if (abs(surfPos.z - fz) < 27.0) {
                    fxp = SampleFloorBelowSmooth(surfPos + float3(11.0, 0.0, 0.0));
                    fxm = SampleFloorBelowSmooth(surfPos - float3(11.0, 0.0, 0.0));
                    fyp = SampleFloorBelowSmooth(surfPos + float3(0.0, 11.0, 0.0));
                    fym = SampleFloorBelowSmooth(surfPos - float3(0.0, 11.0, 0.0));
                }
            }
            float relief = abs(fxp - fxm) + abs(fyp - fym);
            float trust = 1.0 - smoothstep(8.0, 16.0, relief);
            float3 mapN = normalize(float3((fxm - fxp) * trust, (fym - fyp) * trust, 22.0));
            float slopeTaper =
                1.0 - smoothstep(0.10, 0.40, length(float2(fxp - fxm, fyp - fym)) / 22.0);
            float onFloor = 1.0 - smoothstep(3.0 + relief * trust, 9.0 + 2.0 * relief * trust,
                                             abs(surfPos.z - fz));
            surfNormal = normalize(lerp(surfNormal, mapN,
                                        onFloor * smoothstep(0.3, 0.6, surfNormal.z)));
            baseColor = ApplySurfaceCoating(baseColor, surfPos, surfNormal, -rayDir, cavity,
                                            hitDist, px, slopeTaper, onFloor, depth, depthPlane);
        }
#endif
#if ENV_COAT_WET
        [branch] if (wetInfo.x > 0.0) {
            float3 wetNormal = cachedBaseNormal;
            if (!haveBaseNormal) {
                float wetCavity;
                float3 wetPlane;
                wetNormal = CoatingBaseNormal(at, depth, atPos, -rayDir, wetCavity, wetPlane);
                if (any(at != px)) {
                    surfPos = SurfacePointAt(px, atPos, wetNormal);
                    hitDist = min(length(surfPos - gCamPos), maxDist);
                }
            }
            baseColor = ApplyWetGround(baseColor, surfPos, wetNormal, -rayDir, hitDist, preset);
        }
#endif
    }

    float4 m = float4(0.0, 0.0, 0.0, 1.0);
#if ENV_AIR_VOL
    if (hasHaze || plumes || wetInfo.z > 0.5) {
        // The air is marched to what this pixel shows. Colour guidance (off on the Effects
        // plates, whose black / white difference must not depend on the scene's colour)
        // splits the half-resolution rebuild on silhouettes and, when the depth is coarser
        // than the picture (upscaling), moves a foreground rim pixel whose depth texel landed
        // on the background onto the foreground's depth.
        float airDepth = depth;
        bool airSky = sky;
        float airHit = hitDist;
        float edgeActivity = 0.0;
        [branch] if (qualityInfo.z > 0.5) {
            uint dw, dh;
            sceneDepth.GetDimensions(dw, dh);
            bool upscaled = dw < uint(screenInfo.x) || dh < uint(screenInfo.y);
            [branch] if (netInfo.x > 1.5 || upscaled) {
                float2 dt = DepthTexelStep();
                float4 nb;
                edgeActivity = EdgeActivity(px, depth, dt, nb);
                [branch] if (upscaled && edgeActivity > 0.0) {
                    bool revZ = cameraPos.w > 0.5;
                    float dNear = nb.x;
                    float2 dirNear = float2(-1.0, 0.0);
                    if (revZ ? nb.y > dNear : nb.y < dNear) { dNear = nb.y; dirNear = float2(1.0, 0.0); }
                    if (revZ ? nb.z > dNear : nb.z < dNear) { dNear = nb.z; dirNear = float2(0.0, -1.0); }
                    if (revZ ? nb.w > dNear : nb.w < dNear) { dNear = nb.w; dirNear = float2(0.0, 1.0); }
                    bool nearer = revZ ? dNear > depth : dNear < depth;
                    bool steep = nearer && !IsSky(dNear) &&
                                 (sky || SymRelDepth(LinearizeDepth(depth), LinearizeDepth(dNear)) > 0.15);
                    if (steep) {
                        int2 lim = int2(screenInfo.xy) - 1;
                        int2 pNear = clamp(int2(px + dirNear * dt), int2(0, 0), lim);
                        int2 pFar = clamp(int2(px - dirNear * dt), int2(0, 0), lim);
                        float d2Near = ColorDistSq(sceneHere, sceneColor.Load(int3(pNear, 0)).rgb);
                        float d2Self = ColorDistSq(sceneHere, sceneColor.Load(int3(pFar, 0)).rgb);
                        if (d2Near < 0.035 && d2Near < 0.35 * d2Self) {
                            airDepth = dNear;
                            airSky = false;
                            airHit = min(length(WorldFromPixelDepth(px, dNear) - gCamPos), maxDist);
                            edgeActivity = 1.0;
                        }
                    }
                }
            }
        }
        if (netInfo.x < 1.5 || !UpsampleMarch(px, airDepth, sceneHere, edgeActivity, m))
            m = AirAlongRay(px, rayDir, airHit, airSky, preset, 1.0);
    }
#endif
    return float4(baseColor * m.a + m.rgb, 1.0);
}

static const float kHalfStepScale = 1.5;
float4 EnvHalfPS(FullscreenVSOut i) : SV_Target {
    float2 px = floor(i.pos.xy) * 2.0;
    if (!LoadView())
        return float4(0.0, 0.0, 0.0, 1.0);
    int preset = int(styleA.x + 0.5);
    if ((preset == 0 || styleA.y <= 0.001) && !PlumesOn() && wetInfo.z <= 0.5)
        return float4(0.0, 0.0, 0.0, 1.0);
    float depth = ReadDepthPx(px);
    float farZ = cameraPos.w > 0.5 ? 1e-5 : (1.0 - 1e-5);
    float3 rayDir = normalize(WorldFromPixelDepth(px, farZ) - gCamPos);
    float maxDist = windTime.w;
    bool sky = IsSky(depth);
    float hitDist = sky ? maxDist
                        : min(length(WorldFromPixelDepth(px, depth) - gCamPos), maxDist);
    return AirAlongRay(px, rayDir, hitDist, sky, preset, kHalfStepScale);
}
