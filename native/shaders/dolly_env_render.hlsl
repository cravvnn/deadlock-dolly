// Weather volumetric raymarch, surface coating, wet ground and hero trail passes
// (EnvRendererDX11). Volumetric raymarch, floor-layer height sampling, flow-mapped 3D
// billow erosion and edge-preserving depth normal reconstruction are adapted from
// Wockstajit/SourceMVM under the MIT License: Copyright (c) 2021 advancedfx.org,
// Copyright (c) 2026 Wockstajit (SOURCE:MVM). See native/src/dolly_env_render_dx11.cpp.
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
static const float kVolumeTop = 1.86; // global volume extent above the floor, in multiples of heightCeiling

struct EmitterGPU {
    float4 posRadius;        // xyz world position, w core radius (u)
    float4 dirSpeed;         // xyz normalized aim direction, w jet speed (u/s)
    float4 colorDensity;     // rgb tint, w density
    float4 coneHeightActive; // x coneCos, y heightMin, z heightMax, w activeWeight
};

struct FogVolumeGPU {
    float4 centerShape;    // xyz world center, w = 0 (box) or 1 (sphere)
    float4 axisXDensity;   // xyz orthonormal local X, w = density * activeWeight
    float4 axisYEdge;      // xyz orthonormal local Y, w = edgeFalloff
    float4 axisZHeight;    // xyz orthonormal local Z, w = heightFalloff
    float4 halfExtentsPad; // xyz scaled half-extents, w = bounding radius
    float4 colorPad;       // rgb scatter albedo, w reserved
};

struct FogLightGPU {
    float4 posRadius;      // xyz world position, w radius
    float4 colorIntensity; // rgb tint, w intensity
};

cbuffer EnvConstants : register(b0) {
    row_major float4x4 invViewProj;
    row_major float4x4 viewProj;
    float4 cameraPos;     // xyz world position, w = 1 if reversed-Z
    float4 screenInfo;    // x width, y height, z 1/width, w 1/height
    float4 gridWindow;    // xy origin (world), zw 1/span (world)
    float4 windTime;      // xy steady wind (u/s), z sim time (s), w max distance (u)
    float4 styleA;        // x preset, y intensity, z heightCeiling, w densityScale
    float4 styleB;        // x wispStrength, y coatingStrength, z marchSteps, w emitterCount
    float4 sunDir;        // xyz normalized sun direction, w enableCoating
    float4 sunColor;      // rgb sun light, w enableEmitterPlumes
    float4 ambientColor;  // rgb sky/ambient, w nearClip
    float4 thinColor;     // rgb thin scatter albedo, w farClip
    float4 denseColor;    // rgb dense scatter albedo, w 1 = puddles reflect the frame
    float4 coatingInfo;   // x growth 0..1, y drift strength, z steady wind speed, w 1 = gpuView
    float4 volumeBounds;  // x lowest floor Z, y highest floor Z + reach, z reach, w 1 = wallReach set
    float4 floorDecode;   // x lowest floor Z, y floor range: decodes the UNORM16 floor map,
                          // z newest track time drawn (s), w 1 = z is set
    float4 netInfo;       // x 2 = composite the air from halfMarch, y edge threshold,
                          // z 1 = driftMap holds a drift potential, w hero count
    float4 trailInfo;     // x 1 = hero trails (2 = and kick-up), y fill-in time (s), z shot start (s), w build-up (s)
    float4 qualityInfo;   // x 1 = high quality, y 1 = clear indoors,
                          // z 1 = colour-guided edge splitting, w reserved
    EmitterGPU emitters[EMITTERS];
    float4 heroes[12];    // xyz feet position of a hero the coating leaves clean
    float4 wetInfo;       // x wet ground 0..1 (0 = off), y footstep ripple count,
                          // z 1 = the kick map holds water splashes, w reserved
    float4 ripples[32];   // xyz footstep centre (world), w birth time (s)
    float4 rippleStyle[32]; // x strength 0..1, yzw reserved
    float4 fogInfo;       // x fog volume count, y stage scatter light count, zw reserved
    FogVolumeGPU fogVolumes[FOG_VOLUMES];
    FogLightGPU fogLights[FOG_LIGHTS];
};

Texture2D<float4> sceneColor : register(t0);
Texture2D<float> sceneDepth : register(t1);
Texture2D<float4> fluidState : register(t2); // xy velocity (u/s), z carried density, w solid
Texture2D<float> airMap : register(t3);      // >0.5 solid, 0..0.498 openness
Texture2D<float> topsMap : register(t4);     // highest solid Z
Texture2D<float4> floorZMap : register(t5);  // 4 packed floor heights, highest first (UNORM16)
Texture2D<float> streetZMap : register(t6);  // street-deck elevation
Texture3D<float> gustNoise3D : register(t7); // 64^3 seamless Perlin-Worley volume
struct ViewData {
    row_major float4x4 viewProj;    // without TAA jitter, for drawing
    row_major float4x4 invViewProj; // with the frame's jitter, matching its depth
    float4 cameraPos;               // xyz world, w 1 when a valid view was found
    float4 right;
    float4 up;
};
StructuredBuffer<ViewData> gpuView : register(t8);
// Sun optical depth through the volume, baked per frame by BakeSunCS: map X, map Y, and
// height above the floor the ray is over, from -18 to the volume reach (volumeBounds.z).
Texture3D<float> sunBake : register(t9);
Texture2D<float4> halfMarch : register(t10); // the air (haze and puffs) at half resolution
Texture2D<float> driftMap : register(t11);   // drift potential 0..2, stored halved (UNORM16)
Texture2D<float> wallReach : register(t14);  // 1 where a wall is within the enclosure's reach
// Kick-up: per texel the latest shot time a running hero passed, made older at the edge of
// the footfall and for slower heroes (MAX-blended with the trail map).
Texture2D<float> kickMap : register(t15);
// The latest kick within a coarse cell (32 u) of each coarse cell (KickPoolPS), so a view
// ray can tell which stretch of it has a fresh kick near.
Texture2D<float> kickNear : register(t16);
// The same over 256 u cells (KickFarPS), so most rays find in a read or two that none is near.
Texture2D<float> kickFar : register(t17);
// Hero trails: the recorded path segments, and the map they are stamped into each frame.
struct TrailSeg {
    float4 a;     // xyz start (world), w its shot time (s)
    float4 b;     // xyz end, w its shot time
    float4 style; // x width scale (1 = hero), y kick-up (1 = hero, 0 = track only)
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

// The camera comes from the constant buffer, or (coatingInfo.w) from a view the GPU
// built for this exact frame. Returns false when that frame had no valid view.
bool LoadView() {
    if (coatingInfo.w > 0.5) {
        ViewData v = gpuView[0];
        gInvViewProj = v.invViewProj;
        gViewProj = v.viewProj;
        gCamPos = v.cameraPos.xyz;
        return v.cameraPos.w > 0.5;
    }
    gInvViewProj = invViewProj;
    gViewProj = viewProj;
    gCamPos = cameraPos.xyz;
    return true;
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


// ---- Hero trails ----
float2 MapUV(float2 worldXY);          // defined with the map helpers below
float SkyOpenAt(float2 uv, float z);
float4 GatherTops(float2 uv, out float2 f);
float BlendCells(float4 v, float2 f);
// Every frame the trails are stamped afresh from the recorded paths up to this frame's shot
// time into a square window that follows the camera (snapped to whole texels), keeping per
// texel the latest time a hero trod it. MAX blending makes the result independent of draw
// order, so a frame depends only on the paths and its own time and camera.
static const float kTrailSpan = 2048.0;  // world units across the window
static const float kTrailTexels = 1024.0;
static const float kTrailCore = 7.0;     // half width of the fully trodden middle (a footpath)
static const float kTrailFeather = 9.0;  // soft shoulder outside it, fading to untouched
static const float kTrailNever = -1.0e9;
// Untrodden texels hold a time this many fill-in times ago (set when the map is cleared),
// and a shoulder fades smoothly out to it, so a track's edge blends into the snow around it
// instead of switching on and off one texel at a time.
static const float kTrailFade = 6.0;
// Pieces are drawn this far past the track's edge so the distance field runs smoothly out to
// where the map's clear value (the same distance) takes over.
static const float kTrailReach = kTrailCore + kTrailFeather + 6.0;

float2 TrailOrigin(float3 cam) {
    float texel = kTrailSpan / kTrailTexels;
    return floor(cam.xy / texel) * texel - 0.5 * kTrailSpan;
}

struct TrailVSOut {
    float4 pos : SV_Position;
    float2 world : TEXCOORD0;
    nointerpolation float4 seg : TEXCOORD1;  // xy start, zw end (world)
    nointerpolation float2 times : TEXCOORD2; // shot times at start and end
    nointerpolation float speed : TEXCOORD3;  // the hero's ground speed on this piece (u/s)
    nointerpolation float2 heights : TEXCOORD4; // foot heights at its start and end
    nointerpolation float2 style : TEXCOORD5; // x width scale, y kick-up (0 = track only)
};

struct TrailStampOut {
    float4 trail : SV_Target0;
    float kick : SV_Target1;
};

TrailVSOut TrailStampVS(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    TrailVSOut o;
    o.pos = float4(2.0, 2.0, 0.0, 1.0); // off screen unless this segment is drawn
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
    // Not yet walked to its end, or long filled in (nothing of it can show any more). Only
    // whole segments: a live store has a hero's cell only once its time has passed, so the
    // same frame draws the same from a store being filled and from one filled long ago.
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
    // Two triangles covering the capsule's bounding box.
    // (0,1,2) = (-,-) (+,-) (-,+); (3,4,5) = (+,-) (+,+) (-,+)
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
    // Normalize distance by width scale so narrower tracks (such as chess pieces) keep the
    // same smooth shoulder fade, rim shape, and outer reach without hard edges.
    float dNorm = d / i.style.x;
    if (dNorm > kTrailReach)
        discard;
    float t = lerp(i.times.x, i.times.y, k);
    // The shoulder reads as older (shallower) track, fading out to untouched at its edge.
    float shoulder = smoothstep(0.0, 1.0, saturate((dNorm - kTrailCore) / kTrailFeather));
    // Cover only lies where the sky is open, and at most one surface at a spot is open to it:
    // a hero walking under a deck or roof leaves no track (the deck above stays clean), and
    // a track on a deck is the deck's (the street below is not open to the sky).
    float footZ = lerp(i.heights.x, i.heights.y, k);
    float underRoof = 1.0 - smoothstep(0.15, 0.45, SkyOpenAt(MapUV(i.world), footZ));
    // Feet off the ground leave no print: the track thins as a hero rises (from 20 u up, gone
    // by 60 u) and comes back as they land, so take-off and landing fade along the path. The
    // ground is the map's top surface here, blended between cells (C0).
    float2 tf;
    float4 tops4 = GatherTops(MapUV(i.world), tf);
    float airborne = smoothstep(20.0, 60.0, footZ - BlendCells(tops4, tf));
    underRoof = max(underRoof, airborne);
    float te = t - max(shoulder, underRoof) * kTrailFade * trailInfo.y;
    // Minus the distance, so MAX blending keeps the nearest piece: the distance to the whole
    // path, smooth through every joint (a rim shaped per piece ringed each joint).
    TrailStampOut o;
    float tw = t - underRoof * kTrailFade * trailInfo.y;
    o.trail = float4(te, -te, lerp(-dNorm, -kTrailReach, underRoof), tw);
    // A footfall kicks cover up where the hero ran: strongest under the feet and for a
    // running hero, weaker toward the track's edge and for one walking (read as older).
    // At the shoulder's edge the kick is older than a puff lives (2 s), so the puffs' footprint
    // fades out there: stopping at 1.2 s left a hard outline the shape of the stamp. The
    // footprint is as wide as the stamp reaches (wider than the track), for the widest and
    // so the softest sides the puffs can have. Track-only segments (style.y == 0) leave no
    // kick-up at all.
    if (i.style.y < 0.5) {
        o.kick = kTrailNever;
    } else {
        float run = saturate((i.speed - 140.0) / 220.0);
        float edgeK = saturate(d / kTrailReach);
        o.kick = t - edgeK * edgeK * 2.2 - (1.0 - run) * 1.5 - underRoof * 10.0;
    }
    return o;
}

// Fraction of the cover settled by shot time x (weather::coating_growth, kRate 3).
float CoverGrown(float x) {
    if (trailInfo.w <= 0.0)
        return 1.0;
    float age = max(x - trailInfo.z, 0.0);
    return min((1.0 - exp(-3.0 * age / trailInfo.w)) / (1.0 - exp(-3.0)), 1.0);
}

// How freshly trodden the ground at p is (x: 1 on a track walked just now, fading as falling
// snow or blown sand fills it in; 0 where no hero walked), how churned (y: trodden again and
// again, or stood on for a while) and how high the rim pushed aside there stands (z, 0..1,
// fading with the track). Zero where trails are off.
float3 TrailAt(float3 p) {
    if (trailInfo.x < 0.5)
        return float3(0.0, 0.0, 0.0);
    float2 uv = (p.xy - TrailOrigin(gCamPos)) / kTrailSpan;
    if (any(uv <= 0.0) || any(uv >= 1.0))
        return float3(0.0, 0.0, 0.0);
    // Cubic B-spline filter from four bilinear taps: no texel diamonds up close.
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
    if (age < 0.0)
        return float3(0.0, 0.0, 0.0);
    float edge = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y));
    // Rescaled so untrodden snow (filled in kTrailFade times over) is exactly untouched.
    float floorFresh = exp(-kTrailFade);
    float fresh = (exp(-age / max(trailInfo.y, 1.0)) - floorFresh) / (1.0 - floorFresh);
    // A track only pressed the cover that had settled when it was made; what fell since
    // lies on top of it.
    float now = CoverGrown(windTime.z);
    float pressed = now > 1e-3 ? saturate(CoverGrown(t) / now) : 0.0;
    float tread = saturate(fresh) * smoothstep(0.0, 0.08, edge) * pressed;
    // Trodden over a long span of time: walked again and again, or stood on.
    float churn = smoothstep(2.0, 20.0, t + m.y) * smoothstep(0.05, 0.35, tread);
    // The snow a foot pushes aside heaps into a low rim around the shoulders, none in the
    // middle (so a track never turns into a ridge as it fills in). It fades as the track it
    // belongs to fills in.
    float dist = -m.z;
    float rimShape = smoothstep(kTrailCore * 0.55, kTrailCore + kTrailFeather * 0.35, dist) *
                     (1.0 - smoothstep(kTrailCore + kTrailFeather * 0.35,
                                       kTrailCore + kTrailFeather, dist));
    float rimAge = windTime.z - m.w;
    float rimFresh = (exp(-max(rimAge, 0.0) / max(trailInfo.y, 1.0)) - floorFresh) /
                     (1.0 - floorFresh);
    float rim = rimShape * saturate(rimFresh) * smoothstep(0.0, 0.08, edge) * pressed;
    // Away from every track there is nothing to scale (and no roof to read for it).
    if (tread <= 0.0 && rim <= 0.0)
        return float3(0.0, 0.0, 0.0);
    // Only on ground open to the sky (where the cover itself lies): never on a street under a
    // deck someone walked on.
    float openHere = smoothstep(0.15, 0.45, SkyOpenAt(MapUV(p.xy), p.z));
    return float3(tread, churn, rim) * openHere;
}


bool IsSky(float d) {
    return cameraPos.w > 0.5 ? (d <= 1e-6) : (d >= 1.0 - 1e-6);
}

// Depth may be rendered below the output size (upscaling); map output pixels onto it.
float ReadDepthPx(float2 px) {
    uint dw, dh;
    sceneDepth.GetDimensions(dw, dh);
    int2 q = clamp(int2((px + 0.5) * float2(dw, dh) * screenInfo.zw), int2(0, 0), int2(dw, dh) - 1);
    return sceneDepth.Load(int3(q, 0));
}

float3 WorldFromPixelDepth(float2 px, float d) {
    float2 uv = (px + 0.5) * screenInfo.zw;
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 clip = float4(ndc, d, 1.0);
    float4 world = mul(gInvViewProj, clip);
    return world.xyz / max(abs(world.w), 1e-6) * (world.w < 0.0 ? -1.0 : 1.0);
}

// Edge-preserving surface normal reconstruction from depth (Turanszki 2019 / atyuwen 2021).
// cavity > 0 in a crease or corner (the neighbours rise above the surface), < 0 on an edge.
// depthPlane: how the stored depth changes per output pixel along x and y on this pixel's own
// surface (stored depth is exactly linear across the screen on a flat surface), and in z the
// slack that reading depth below the output size adds. Zero where no normal could be built.
float3 CoatingBaseNormal(float2 pixel, float depth, float3 center, float3 fallback,
                         out float cavity, out float3 depthPlane) {
    cavity = 0.0;
    depthPlane = float3(0.0, 0.0, 0.0);
    float3 bend[2];
    float bendSpan[2];
    bool both[2];
    // With depth rendered below the output size (upscaling), one output pixel steps would
    // land on the same depth texel and flatten the normal; step whole depth texels instead.
    uint dw, dh;
    sceneDepth.GetDimensions(dw, dh);
    float2 texel = max(float2(1.0, 1.0), ceil(screenInfo.xy / float2(dw, dh)));
    float3 tangent[2];
    [unroll] for (int a = 0; a < 2; ++a) {
        float2 s = a ? float2(0.0, texel.y) : float2(texel.x, 0.0);
        float2 l1 = pixel - s, l2 = pixel - 2.0 * s;
        float2 r1 = pixel + s, r2 = pixel + 2.0 * s;
        bool left = all(l2 >= 0.5) && all(l2 < screenInfo.xy - 0.5);
        bool right = all(r2 >= 0.5) && all(r2 < screenInfo.xy - 0.5);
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

// Selects the highest walkable floor layer <= z + 16u from the 4-layer map grid,
// falling back to street_z when no nav/walkable floor layer is present.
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
        if (codes[i] < 0.5) continue; // no floor in this layer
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

// Henyey-Greenstein forward scattering phase
float PhaseHG(float cosTheta, float g) {
    float g2 = g * g;
    return (1.0 - g2) / (4.0 * 3.14159265 * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 0.08), 1.5));
}


// 1 where open sky lies above a surface at height z, 0 under a roof, bridge deck or
// overhang. Bilinear over the four nearest map cells gives a one-cell soft drip line.
// The four map cells around uv (one Gather) and the bilinear weights between them.
// Gather order: x = (0,1), y = (1,1), z = (1,0), w = (0,0).
float4 GatherTops(float2 uv, out float2 f) {
    uint w, h;
    topsMap.GetDimensions(w, h);
    float2 g = uv * float2(w, h) - 0.5;
    float2 b = floor(g);
    f = g - b;
    // Gather at the corner the four cells share, so the cells always match `f` (gathering
    // at uv itself can pick a neighbouring quad a sub-texel off and draw dashed lines).
    return topsMap.GatherRed(linearClamp, (b + 1.0) / float2(w, h));
}

float BlendCells(float4 v, float2 f) {
    return lerp(lerp(v.w, v.z, f.x), lerp(v.x, v.y, f.x), f.y);
}

// Soft in height as well as across cells: a hard roof test against this pixel's own z
// flipped cell by cell along height contours and drew straight-edged panels on ramps.
float SkyOpenAt(float2 uv, float z) {
    if (!OnMap(uv)) return 1.0;
    float2 f;
    float4 tops = GatherTops(uv, f);
    f = f * f * (3.0 - 2.0 * f);
    return BlendCells(1.0 - smoothstep(14.0, 34.0, tops - z), f); // centred on 24 u as before
}

// Shadow under roofs, blended per cell so a tall roof's height never bleeds across the
// wall below it (blending heights first did).
float RoofShadowAt(float2 uv, float z) {
    if (!OnMap(uv)) return 1.0;
    float2 f;
    float4 tops = GatherTops(uv, f);
    float4 lit = 1.0 - smoothstep(24.0, 160.0, tops - z);
    return lerp(0.38, 1.0, BlendCells(lit, f));
}


// Drift potential at a map point: 1 on open ground, more in the lee of walls and at their
// foot, less where the wind sweeps (see map_grid::bake_drift_potential). Even without one.
float DriftAt(float2 uv) {
    if (netInfo.z < 0.5 || !OnMap(uv)) return 1.0;
    return driftMap.SampleLevel(linearClamp, uv, 0) * 2.0;
}

// 1 on a hero (feet to head, a little wider than the body), so cover never lands on one.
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

// The hero whose footprint holds p (feet to head, a little wider than the body): returns how
// fully p lies in it (0..1) and that hero's soles height.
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

// How much open sky lies over a cover point, softened across about a cell and a half: blown
// snow and sand reach in a little under an overhang and thin out, and the one-cell blend of
// the roof map no longer draws a scallop for every cell along a diagonal roof edge.
// Cover blown in under a shelter (a bridge, a doorway) from its open edges, mostly from the
// side the wind comes from: strongest at the edge, gone about 110 u in, and never through a
// wall. 0 where no open sky lies upwind within reach (or in still air).
// How much of a wall lies at uv: each of the four nearest cells classified as wall or not
// before blending (a wall never blurs into the open cells beside it), C0 across cells.
float WallAt(float2 uv) {
    uint w, h;
    airMap.GetDimensions(w, h);
    float2 g = uv * float2(w, h) - 0.5;
    float2 b = floor(g);
    float2 f = g - b;
    float4 m = airMap.GatherRed(linearClamp, (b + 1.0) / float2(w, h));
    return BlendCells(step(0.501, m), f);
}

// Cover blown in under a shelter (a bridge, a doorway) from its open edges, mostly from the
// side the wind comes from: strongest at the edge, gone about 100 u in, never through a wall
// (taps at most 20 u apart, so even a one-cell wall stops it), and not into a spot closed in
// by walls on most sides (a room through its door). `enclosedHere` is that spot's Enclosure.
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


// The wind's shaping of the drifts, growing over the shot: about a third set at the start,
// the rest building over the first half minute or so, so cover visibly piles up against walls
// and thins on wind-swept ground as a shot plays. A function of the shot time alone.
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

// How deep a full blanket lies, in world units: ankle-deep snow, a shallow layer of sand.
float BlanketMax(int preset) {
    if (preset == 6) return 8.0; // snow
    if (preset == 1) return 4.0; // sandstorm sand
    if (preset == 2 || preset == 4) return 2.0; // dust, ash
    return 0.0;
}

// The blanket's top above its ground at xy (world units) for a blanket `depth` deep:
// pressed down along tracks, raised a little along their rims.
float BlanketTopAt(float2 xy, float z, float depth) {
    float3 tr = TrailAt(float3(xy, z));
    return depth * (1.0 - 0.6 * tr.x + 0.25 * tr.z);
}

// The blanket's depth for a cover amount: none while it is still a dusting, full once the
// sheet has closed.
float BlanketDepth(int preset, float amount) {
    return BlanketMax(preset) * saturate((amount * 1.45 - 0.6) / 0.9);
}

// The highest floor of map cell q at or below zLim; false when it has none.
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

// The floor below p blended between the four nearest cells (those within a curb's step of
// this cell's floor), so heights read from the map have no per-cell stairs.
// Every weight is continuous in position: a cell with no floor (under a pillar) weighs
// nothing instead of borrowing a neighbour's floor, and a cell can only claim to be the
// highest floor as its own weight fades in. Either cut drew teeth and hard edges.
// One map cell's floor below zLim (FloorBelowCell, with the edge clamp): x height, y 1 when
// the cell has one.
float2 FloorCellAt(int2 q, int2 dims, float zLim) {
    float h;
    bool valid = FloorBelowCell(clamp(q, int2(0, 0), dims - 1), zLim, h);
    return float2(h, valid ? 1.0 : 0.0);
}

// The blend of a 2 x 2 block of cells (c0 = b, c1 = b + x, c2 = b + y, c3 = b + x + y) at
// fraction g - b; see SampleFloorBelowSmooth.
float BlendFloorCells(float2 c0, float2 c1, float2 c2, float2 c3, float2 f, float street) {
    f = f * f * (3.0 - 2.0 * f); // no creases at cell centres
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
        // Keep floors near the highest one (a curb's step blends; a ledge's drop does not).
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

// Round specks (glints, flecks) fixed on the ground: `density` of the cell x cell squares
// hold one. A speck spreads over at least a pixel and dims to keep its energy, so far
// away specks fade into the average instead of flickering as squares.
float RoundSpeck(float3 p, float cell, float density, float footprint, float seed) {
    // Cells by map position only: the street lies right on z = 256, so height in the cell
    // flipped specks on and off along every height contour.
    float3 c = float3(floor(p.xy / cell), 0.0);
    if (Hash3(c + seed) > density) return 0.0;
    float2 center = (c.xy + 0.2 + 0.6 * float2(Hash3(c + seed + 1.7), Hash3(c + seed + 3.1))) * cell;
    float r = max(0.3, footprint * 0.7);
    float d = length(p.xy - center);
    return (1.0 - smoothstep(r * 0.4, r, d)) * saturate(0.09 / (r * r));
}

// How boxed in by walls a point is: 0 in the open; at a wall's foot about 3/8 beside a
// straight wall and 5/8 in an inside corner (28 u out: about 1/8 and 3/8), where drifts
// pile highest. Eight map taps 36 u around the point.
// `away` points from the walls toward open ground; it turns smoothly around a pillar's
// corners, where per-face normals jump.
// Two staggered rings (36 u and 60 u) of the blended solid map, unsharpened: a single
// sharpened ring stepped cell by cell along a wall and scalloped the bank's top.
float EnclosureDir(float2 xy, out float2 away) {
    float s = 0.0;
    away = float2(0.0, 0.0);
    // No wall within reach of any tap: every tap reads open ground, so the result is
    // exactly 0 and the search can be skipped.
    if (volumeBounds.w > 0.5) {
        float2 ruv = MapUV(xy);
        if (OnMap(ruv)) {
            uint rw, rh;
            wallReach.GetDimensions(rw, rh);
            int2 rq = clamp(int2(floor(ruv * float2(rw, rh))), int2(0, 0), int2(rw, rh) - 1);
            if (wallReach.Load(int3(rq, 0)) < 0.5)
                return 0.0;
        }
    }
    [unroll] for (int k = 0; k < 16; ++k) {
        float a = k * 0.3926991;
        float2 dir = float2(cos(a), sin(a));
        float2 uv = MapUV(xy + dir * ((k & 1) ? 60.0 : 36.0));
        // airMap holds sky openness in 0..0.5 and walls as 1: only the part above 0.5 is wall.
        float solid = OnMap(uv) ? saturate((airMap.SampleLevel(linearClamp, uv, 0) - 0.5) * 2.0) : 0.0;
        s += solid;
        away -= dir * solid;
    }
    return s * 0.0625;
}

float Enclosure(float2 xy) {
    float2 away;
    return EnclosureDir(xy, away);
}

// How high a drift banks against a wall at full cover, in world units.
float BankHeight(int preset) {
    if (preset == 6) return 16.0; // snow
    if (preset == 1) return 10.0; // sandstorm sand
    if (preset == 2) return 6.0;  // dust
    if (preset == 4) return 5.5;  // ash
    return 0.0;
}


// The sky a wet surface mirrors when nothing on screen is in the way: the ambient sky,
// brighter toward the horizon, with the sun's glint.
float3 SkyReflection(float3 r) {
    float up = saturate(r.z);
    float3 horizon = ambientColor.rgb * 1.15 + sunColor.rgb * 0.12;
    float3 zenith = ambientColor.rgb * 0.8;
    float s = saturate(dot(r, sunDir.xyz));
    return lerp(horizon, zenith, sqrt(up)) + sunColor.rgb * (pow(s, 900.0) * 5.0 + pow(s, 48.0) * 0.2);
}

// How far the point q lies behind what the frame shows at its pixel (> 0 = behind), and
// that pixel's uv. False when q leaves the screen or is behind the camera.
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
    if (IsSky(d)) return true; // nothing on screen there: keep marching
    behind = length(q - gCamPos) - length(WorldFromPixelDepth(px, d) - gCamPos);
    return true;
}

// What a puddle at p mirrors along r: rgb, and a = how much of it came from the frame
// itself (0 = the sky only). With reflections allowed, the ray marches through the frame
// (12 growing steps to ~600 u in Standard, 20 finer steps to ~820 u in High, then binary
// halvings); anything it misses, leaves the screen for, or finds only faintly falls back
// smoothly to the sky.
float4 PuddleReflection(float3 p, float3 r, float footprint) {
    float3 sky = SkyReflection(r);
    if (denseColor.w < 0.5) return float4(sky, 0.0);
    // A ripple-tilted ray at a low view can point under the ground and "hit" it at once,
    // darkening half of each ring into a crescent.
    r.z = max(r.z, 0.03);
    r = normalize(r);
    bool hq = qualityInfo.x > 0.5;
    int maxSteps = hq ? 20 : 12;
    int refineSteps = hq ? 5 : 4;
    float dtGrow = hq ? 1.18 : 1.25;
    float fadeStart = hq ? 500.0 : 380.0;
    float fadeEnd = hq ? 820.0 : 600.0;
    // A start fixed per world point (deterministic) keeps hit/miss boundaries from lining
    // up into contours that follow whatever is reflected.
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

// How much of a point is standing water: flat, open ground fills first in broad hollows
// and sheltered drainage spots, and the pools spread as the rain goes on. Continuous
// domain-warped noise + smooth drift potential (no per-cell steps or boxy outlines).
float PuddleAmount(float3 p, float3 n, float coat, float open, float cavity) {
    // Ground normals come from the map's own slope on known floors, so this thins water
    // smoothly on ramps instead of cutting it at a fixed angle.
    float flat = smoothstep(0.9, 0.985, n.z);
    if (flat * open <= 0.001) return 0.0;
    float2 warp = float2(Fbm3(float3(p.xy * 0.0022, 4.1)) - 0.5,
                         Fbm3(float3(p.xy * 0.0022 + 19.3, 8.7)) - 0.5) * 42.0;
    float2 q = p.xy + warp;
    float hollow = Fbm3(float3(q * 0.0034, 7.3)) +
                   (Fbm3(float3(q * 0.019, 2.9)) - 0.5) * 0.14;
    // Sheltered low-wind spots (continuous drift map) hold slightly more water.
    float drainBias = (DriftAt(MapUV(p.xy)) - 1.0) * 0.08;
    hollow += drainBias;
    // About a sixth of open flat ground at the storm's default cover, over half at full.
    float threshold = 0.93 - 0.45 * coat;
    float depth = saturate((hollow - threshold) / 0.24);
    return smoothstep(0.0, 0.35, depth) * flat * open;
}

float2 Rot2(float2 v, float c, float s) {
    return float2(v.x * c - v.y * s, v.x * s + v.y * c);
}

// Raindrop rings on standing water: rotated, non-commensurate cell scales with a 2x2
// neighborhood check so rings never clip at cell boundaries or tile, using a smooth
// damped capillary wave derivative. Stateless in time.
float2 RippleSlope(float2 xy, float time, float rate, bool hq) {
    static const float scales[4] = {14.3, 19.7, 26.9, 9.7};
    static const float cosA[4] = {1.0, 0.42666, -0.67361, -0.73305};
    static const float sinA[4] = {0.0, 0.90441, 0.73909, -0.68018};
    static const float maxR[4] = {6.2, 8.2, 10.5, 4.2};
    static const float waveW[4] = {1.35, 1.65, 2.0, 0.95};
    static const float amp[4] = {1.0, 0.82, 0.65, 0.55};
    int layers = hq ? 4 : 3;
    float2 slope = float2(0.0, 0.0);
    [loop] for (int layer = 0; layer < layers; ++layer) {
        float sc = scales[layer];
        float2 rxy = Rot2(xy, cosA[layer], sinA[layer]);
        float2 q = rxy / sc;
        float2 base = floor(q - 0.5);
        float2 layerSlope = float2(0.0, 0.0);
        [unroll] for (int oy = 0; oy < 2; ++oy) {
            [unroll] for (int ox = 0; ox < 2; ++ox) {
                float2 cell = base + float2(ox, oy);
                float h = Hash3(float3(cell, layer * 17.3 + 1.1));
                float h2 = Hash3(float3(cell, layer * 17.3 + 6.7));
                float2 center = (cell + 0.18 + 0.64 * float2(h, h2)) * sc;
                float phase = frac(time * rate * lerp(0.82, 1.18, h) + h * 7.13 + h2 * 3.71);
                float2 d = rxy - center;
                float dist = length(d);
                float r = dist - phase * maxR[layer];
                float w = waveW[layer];
                float u = r / w;
                if (abs(u) < 2.6) {
                    float env = exp(-u * u);
                    float k = 2.1;
                    float ds = ((-2.0 * u / w) * cos(k * r) - k * sin(k * r)) * env;
                    float fade = smoothstep(0.0, 0.08, phase) * (1.0 - phase) * (1.0 - phase);
                    layerSlope += (d / max(dist, 1e-3)) * (ds * fade * amp[layer]);
                }
            }
        }
        // Rotate slope back into world XY.
        slope += Rot2(layerSlope, cosA[layer], -sinA[layer]);
    }
    return slope;
}

// Rain: open ground darkens as it soaks and takes a glossy wet sheen; standing water pools
// on flat ground and mirrors the sky (and, where allowed, the frame), stirred by raindrops.
float3 ApplyWetness(float3 baseColor, float3 surfPos, float3 surfNormal, float3 viewDir,
                    float coat, float open, float cavity, float footprint) {
    float upMask = smoothstep(0.28, 0.78, surfNormal.z);
    float wet = saturate(coat * 3.0) * open * lerp(0.3, 1.0, upMask);
    if (wet <= 0.001) return baseColor;
    bool hq = qualityInfo.x > 0.5;

    // Soaked porous surfaces darken and deepen slightly in saturation, with gentle
    // continuous world-space sheen variation (no flat uniform darken).
    float luma = dot(baseColor, float3(0.2126, 0.7152, 0.0722));
    float maxC = max(baseColor.r, max(baseColor.g, baseColor.b));
    float minC = min(baseColor.r, min(baseColor.g, baseColor.b));
    float chroma = maxC - minC;
    // Bright, low-chroma snow ground gets a subtle wet-slush sheen instead of dark mirror holes.
    float snowGround = smoothstep(0.48, 0.72, luma) * (1.0 - smoothstep(0.10, 0.24, chroma));
    float lit = lerp(0.35, 1.0, saturate(luma / 0.25));
    float dampVar = lerp(0.88, 1.12, ValueNoise3(float3(surfPos.xy * 0.018, 4.7)));
    float3 soaked = lerp(float3(luma, luma, luma), baseColor, 1.0 + 0.16 * wet * (1.0 - snowGround));
    float soakDark = lerp(0.58, 0.88, snowGround);
    float3 color = soaked * lerp(1.0, soakDark, saturate(wet * dampVar));

    // Thin water film: grazing sky Fresnel + crisp wet specular sheen on non-puddle ground.
    // Uses sky/sun only (never reflected frame content), preserving layer-take rules.
    float nv = saturate(dot(surfNormal, viewDir));
    float film = 0.025 + 0.975 * pow(1.0 - nv, 5.0);
    float3 sun = normalize(sunDir.xyz);
    float3 halfVec = normalize(sun + viewDir);
    float nh = saturate(dot(surfNormal, halfVec));
    float specSheen = (pow(nh, 42.0) * 0.26 + pow(nh, 140.0) * 0.45) * lit;
    color += SkyReflection(reflect(-viewDir, surfNormal)) * film * wet * upMask * (0.42 * dampVar) *
                 lerp(1.0, 0.45, snowGround) +
             sunColor.rgb * specSheen * wet * upMask * dampVar * lerp(1.0, 0.65, snowGround);

    float puddle = PuddleAmount(surfPos, surfNormal, coat, open, cavity) * lerp(1.0, 0.22, snowGround);
    // Soft damp meniscus rim around puddles.
    float meniscus = smoothstep(0.0, 0.25, puddle) * (1.0 - smoothstep(0.25, 0.65, puddle));
    color *= lerp(1.0, lerp(0.86, 0.96, snowGround), meniscus);

    float rainRate = 0.7 + 0.65 * styleA.y;
    if (puddle > 0.001) {
        // Drops only where a pixel can resolve the rings; they stir harder in heavier rain.
        float stir = (1.0 - saturate(footprint / 1.3)) * saturate(styleA.y) * open;
        float2 slope = stir > 0.001 ? RippleSlope(surfPos.xy, windTime.z, rainRate, hq) * stir
                                    : float2(0.0, 0.0);
        float3 pn = normalize(float3(-slope * 0.24, 1.0));
        float pnv = saturate(dot(pn, viewDir));
        float fresnel = 0.02 + 0.98 * pow(1.0 - pnv, 5.0);
        float4 mirror = PuddleReflection(surfPos, reflect(-viewDir, pn), footprint);
        // Shallow at the pool's edge, so it never reads as a dark stain with a hard outline.
        float3 water = baseColor * lerp(lerp(0.56, 0.84, snowGround), lerp(0.44, 0.78, snowGround), puddle);
        float mirrorStr = fresnel * lerp(1.0, 0.35, snowGround);
        float3 pool = lerp(water, mirror.rgb * lerp(lit, 1.0, mirror.a), mirrorStr);
        color = lerp(color, pool, puddle);
    }
    return color;
}

// Wet ground footstep rings (wetInfo.y of them): each expands from its footstep over
// kFootRippleLife, a damped capillary band whose slope tilts the water's normal. Keyed
// to the replay clock only. ring = how much ring crest lies here (for a faint glint).
static const float kFootRippleLife = 1.3;
float2 FootRippleSlope(float3 p, out float ring) {
    ring = 0.0;
    float2 slope = float2(0.0, 0.0);
    int count = min(int(wetInfo.y + 0.5), 32);
    [loop] for (int k = 0; k < count; ++k) {
        float age = windTime.z - ripples[k].w;
        if (age < 0.0 || age >= kFootRippleLife) continue;
        // A ring on a deck above or a street below is not this surface's.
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

// Wet ground (wetInfo.x): near-horizontal upward ground darkens as it soaks and takes a
// sky and sun sheen; smooth low-frequency world-space basins hold puddles whose fill
// grows with the wetness; hero footsteps ring the water. Sky and walls are untouched.
float3 ApplyWetGround(float3 baseColor, float3 p, float3 n, float3 viewDir, float hitDist,
                      int preset) {
    float flat = smoothstep(0.80, 0.97, n.z);
    if (flat <= 0.001) return baseColor;
    float heroMask = HeroMask(p);
    if (heroMask >= 0.999) return baseColor;
    float amount = saturate(wetInfo.x);
    float wet = amount * flat;
    // Rain has already soaked its ground (ApplyWetness): darken less on top of it.
    float soak = preset == 5 ? 0.45 : 1.0;
    float luma = dot(baseColor, float3(0.2126, 0.7152, 0.0722));
    float maxC = max(baseColor.r, max(baseColor.g, baseColor.b));
    float minC = min(baseColor.r, min(baseColor.g, baseColor.b));
    float snowGround = smoothstep(0.48, 0.72, luma) * (1.0 - smoothstep(0.10, 0.24, maxC - minC));
    float lit = lerp(0.35, 1.0, saturate(luma / 0.25));
    float3 deep = lerp(float3(luma, luma, luma), baseColor, lerp(1.12, 1.0, snowGround));
    float3 color = lerp(baseColor, deep * lerp(0.62, 0.88, snowGround), saturate(wet * soak));

    // Puddle basins: domain-warped low-frequency noise fixed to the world, filling from
    // the hollows outward as the ground gets wetter.
    float2 warp = float2(Fbm3(float3(p.xy * 0.0019, 5.3)) - 0.5,
                         Fbm3(float3(p.xy * 0.0019 + 31.7, 2.1)) - 0.5) * 48.0;
    float basin = Fbm3(float3((p.xy + warp) * 0.0031, 9.1)) +
                  (Fbm3(float3((p.xy + warp) * 0.017, 6.4)) - 0.5) * 0.12;
    float threshold = 0.97 - 0.52 * amount;
    float puddle = smoothstep(0.0, 0.3, saturate((basin - threshold) / 0.22)) * flat *
                   lerp(1.0, 0.22, snowGround);

    // Footstep rings live in the water: puddles fully, damp ground faintly. Detail a
    // pixel cannot resolve fades instead of crawling.
    float footprint = hitDist * 2.0 * screenInfo.w;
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
    // The ring crests catch a little more sky.
    color += sky * (0.18 * saturate(ring) * water * amount);
    return lerp(color, baseColor, heroMask);
}


// Snow, sand and ash cover. Where it settles comes from the per-shot drift potential, so
// it repeats exactly at every replay time; every visible edge comes from this pixel's
// depth and world-fixed noise. Detail finer than a pixel fades instead of crawling.
float3 ApplySurfaceCoating(float3 baseColor, float3 surfPos, float3 surfNormal, float3 viewDir,
                           float cavity, float hitDist, float2 px, float slopeTaper,
                           float onFloor, float depth, float3 depthPlane) {
    // Coating settles over time (coatingInfo.x grows 0..1 from the shot start).
    float coat = styleB.y * coatingInfo.x;
    if (sunDir.w < 0.5 || coat <= 0.001) return baseColor;
    int preset = int(styleA.x + 0.5);
    // Rain keeps heroes dry outright; snow and sand bury their feet instead (below).
    float heroMask = (preset == 5) ? HeroMask(surfPos) : 0.0;
    if (heroMask >= 0.999) return baseColor;

    float2 uv = MapUV(surfPos.xy);
    float open = (preset == 5) ? SkyOpenAt(uv, surfPos.z) : CoverOpenAt(surfPos);
    // World size of one pixel at this distance (about a 90 degree view).
    float footprint = hitDist * 2.0 * screenInfo.w;
#if ENV_COAT_WET
    if (preset == 5)
        return lerp(ApplyWetness(baseColor, surfPos, surfNormal, viewDir, coat, open, cavity,
                                 footprint),
                    baseColor, heroMask);
#endif
#if !ENV_COAT_SOLID
    // Solid cover is compiled out: the renderer only selects this permutation when the
    // coating can be rain alone (returned above).
    return baseColor;
#else
    float upMask = smoothstep(0.28, 0.78, surfNormal.z);

    float amount = coat * lerp(1.0, DriftAt(uv), DriftShaping());
    // Cover runs thicker along wall feet and thickest in inside corners.
    float bankMax = BankHeight(preset);
    // One enclosure read per pixel, shared with the wall bank below.
    float2 away = float2(0.0, 0.0);
    float enclosedHere = 0.0;
    if (bankMax > 0.0) {
        enclosedHere = EnclosureDir(surfPos.xy, away);
        amount *= 1.0 + 0.35 * smoothstep(0.15, 0.4, enclosedHere) +
                  0.6 * smoothstep(0.38, 0.62, enclosedHere);
    }
    // Blown in under shelter (only matters where the sky is mostly closed: exact to skip).
    if (open < 0.75)
        open = max(open, 0.75 * ShelterCreep(surfPos, bankMax > 0.0 ? enclosedHere
                                                                    : Enclosure(surfPos.xy)));

    // Top cover. Nothing here reads depth differences (creases): the game's depth bands
    // with distance, and anything built on it drew rings around the camera.
    // Light cover is an even dusting the ground shows through; it closes into a full sheet
    // as cover rises. Only gentle, soft variation: bare holes read as dark stains in haze.
    // (Noise is evaluated only where it can change the result; skipping it elsewhere is
    // exact.)
    float top = 0.0;
    if (upMask * open > 0.0) {
        float noise = Fbm3(surfPos * 0.0085);
        top = saturate(amount * 1.45) * lerp(0.82, 1.12, noise) * upMask * open;
    }
    // Fine grain in the dusting, only where a pixel can resolve it. At top >= 1 it cannot
    // matter (the saturate below hides it) except for sand, whose streaks can pull it back.
    float fine = 1.0 - saturate(footprint / 4.0);
    bool sandy = (preset == 1 || preset == 2);
    if (fine > 0.0 && top > 0.0 && (sandy || top < 1.0))
        top *= 1.0 + (Fbm3(float3(surfPos.xy * 0.07, 3.1)) - 0.5) * 0.5 * fine * (1.0 - top);
    // Blown sand thins in broad, faint streaks along the wind.
    if (preset == 1 || preset == 2)
        top *= 1.0 - 0.15 * smoothstep(0.35, 0.7, ValueNoise3(float3(surfPos.xy * 0.0045, 11.0)));
    top = saturate(top);

    // Wall foot: a steep surface low above its floor is buried by a bank whose height
    // follows the drift just out from the wall, where the sky is open. The floor height
    // is blended between cells and the bank's top line varies only along the wall, so the
    // bank stays one smooth line.
    float wall = 0.0;
    float steep = 1.0 - smoothstep(0.2, 0.5, surfNormal.z);
    if (bankMax > 0.0 && steep > 0.001) {
        // Out from the wall: the face's normal blended continuously with the map's own
        // direction away from walls (which turns smoothly round a pillar's corners). A hard
        // choice between the two made the reach jump about half a cell.
        float2 nxy = surfNormal.xy / max(length(surfNormal.xy), 1e-3);
        float2 outDir = normalize(nxy + away * 0.5 + 1e-5);
        float2 outXY = surfPos.xy + outDir * 28.0;
        float2 outUV = MapUV(outXY);
        // Floor first; the sky is then tested at the bank's foot, so nothing changes up the
        // face, and over two reaches, so one tap always clears the roof map's wall fringe.
        float floorZ = SampleFloorBelowSmooth(float3(outXY, surfPos.z));
        float outOpen = max(SkyOpenAt(outUV, floorZ + 8.0),
                            SkyOpenAt(MapUV(surfPos.xy + outDir * 52.0), floorZ + 8.0));
        // Steps and curbs are finer than the map, which blends a staircase into a ramp. Read
        // just out from the face, that ramp sits about halfway up each riser, so sand fills
        // every step's inner corner the same way instead of baring some risers and burying
        // others (measured only 28 u out, the floor lay steps below and banks ended abruptly).
        float floorNear = SampleFloorBelowSmooth(float3(surfPos.xy + outDir * 6.0, surfPos.z));
        float above = surfPos.z - max(floorZ, min(floorNear, floorZ + 16.0));
        float bankDrift = lerp(1.0, DriftAt(outUV), DriftShaping());
        // About half enclosed at a straight wall's face, three quarters in an inside corner
        // (drifts pile up to about twice as high there), less round an outside corner (the
        // wind scours it). Gentle ramps only: a tight curve here turned the map's cell
        // creases into teeth.
        float shape = 0.7 + 0.3 * saturate((enclosedHere - 0.2) / 0.3) +
                      0.9 * saturate((enclosedHere - 0.5) / 0.3);
        float bank = bankMax * saturate(coat * bankDrift * 1.4 - 0.1) * min(bankDrift, 1.3) *
                     shape;
        float bankLine = bank * (0.8 + 0.4 * ValueNoise3(float3(surfPos.xy * 0.012, 5.0)));
        // The bank rises from the top of the blanket lying at the wall's foot, and the face
        // stays solid up to a little above that top, so the blanket and the bank meet
        // without a see-through band.
        float footDepth = BlanketDepth(preset, coat * bankDrift) * outOpen;
        float aboveTop = above - footDepth;
        // A drift meets a wall as a curved fillet: solid at the foot, thinning over most
        // of its height, so its top is a soft rise rather than a painted line.
        float edge = 2.0 + footprint * 1.5;
        float h = saturate(aboveTop / max(bankLine + edge, 1.0));
        wall = steep * outOpen * smoothstep(-10.0, -4.0, above) *
               (1.0 - h * h * (3.0 - 2.0 * h)) * saturate(bank / 2.0);
        wall = max(wall, steep * outOpen * smoothstep(-10.0, -4.0, above) *
                             (1.0 - smoothstep(footDepth + 1.0, footDepth + 3.0 + edge, above)) *
                             smoothstep(0.5, 2.0, footDepth));
    }


    // Where heroes walked, the cover is pressed thin and darker until it fills back in.

    // Near the camera the blanket has real thickness along tracks: trace the view ray back
    // from the ground point through the last few units to where it meets the blanket's top,
    // and read the tracks there (so they cut into the snow as the view moves), then look
    // toward the sun from that point for a rim standing in the way. Faded with distance and
    // at grazing views; nothing to do away from tracks (the top is then flat and parallel).
    float3 trailPos = surfPos;
    float rimOcc = 0.0;
    // The tracks at the ground point itself, when the trace below has read them already.
    float3 trailAtSurf = float3(0.0, 0.0, 0.0);
    bool haveSurf = false;
    {
        // Faded out by a 15 degree view (from 30): nearly edge-on, any trace steps show.
        float fade = (1.0 - smoothstep(1200.0, 1600.0, hitDist)) * smoothstep(0.26, 0.5, viewDir.z);
        // Thinned at curbs and steps (slopeTaper): the shift would otherwise jump where a
        // track crosses a curb's face, which is not traced.
        float depth = BlanketDepth(preset, amount) * upMask * open * fade * slopeTaper;
        // Only the hero's own body skips the trace (its boots are handled by the footprint
        // below). The ground around the feet is traced like any other: skipping the whole
        // footprint drew a round seam around every hero.
        float soles;
        float onHero = HeroFootprint(surfPos, soles) * smoothstep(1.0, 3.0, surfPos.z - soles);
        if (depth > 0.5 && trailInfo.x > 0.5 && onHero <= 0.0) {
            // Height gained over the ground per unit walked back toward the camera, and the
            // reach: the blanket's full height, at most 32 u across the ground.
            float rise = dot(viewDir, surfNormal) / max(surfNormal.z, 0.3);
            float across = max(length(viewDir.xy), 1e-3);
            float sMax = min(depth * 1.35 / max(rise, 0.05), 32.0 / across);
            float3 far3 = TrailAt(float3(surfPos.xy + viewDir.xy * sMax, surfPos.z));
            float3 here3 = TrailAt(surfPos);
            trailAtSurf = here3;
            haveSurf = true;
            if (max(max(far3.x, far3.z), max(here3.x, here3.z)) > 0.001) {
                float sPrev = sMax;
                // The blanket's top at the far end, from the read above (BlanketTopAt there).
                float ePrev = sMax * rise - depth * (1.0 - 0.6 * far3.x + 0.25 * far3.z);
                float sHit = 0.0;
                // Exports take twice the steps (styleB.z is 128 there).
                int traceSteps = styleB.z > 100.0 ? 24 : 12;
                [loop] for (int st = 1; st <= traceSteps; ++st) {
                    float sNow = sMax * (1.0 - float(st) / float(traceSteps));
                    float eNow = sNow * rise - BlanketTopAt(surfPos.xy + viewDir.xy * sNow,
                                                            surfPos.z, depth);
                    if (eNow <= 0.0) {
                        // Halve the crossing step four times, then one secant step: a single
                        // secant step left the 8 steps visible as terraces along rim outlines
                        // seen nearly edge-on.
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
                // Rim shadow: the horizon toward the sun over the next 16 u.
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
    // (The trace ended on the ground point itself wherever no track cut the view: the same
    // read, taken once.)
    float3 trailHere = trailAtSurf;
    if (!haveSurf || any(trailPos.xy != surfPos.xy))
        trailHere = TrailAt(trailPos);
    float3 trail = trailHere * upMask;
    float tread = trail.x;
    // Churned snow is broken into lumps with the ground showing between them.
    float lumps = (trail.y > 0.0) ? Fbm3(float3(surfPos.xy * 0.09, 21.0)) : 0.5;
    float churn = trail.y;
    float churnGaps = 1.0 - 0.35 * churn * smoothstep(0.35, 0.65, 1.0 - lumps);

    // The blanket lying on this ground (thinned toward curbs and stairs, none off the map's
    // floors) and how opaque it is: thick cover hides the ground entirely.
    // Opacity ignores the taper and the on-floor test: the game's ground and the map's
    // 22 u floors disagree by a few units, and opacity built on that drew scalloped
    // see-through contours across open ground. Those two only shape the thickness.
    float depthHere = BlanketDepth(preset, amount) * upMask * open * (1.0 - 0.6 * tread);
    float solid = smoothstep(0.5, 2.0, depthHere) * churnGaps;

    // Heroes stand in it: inside a hero's footprint, whatever lies below the blanket's top
    // at the hero's soles is snow (the boots sink in); above it the hero stays clean. A hero
    // well above the floor (jumping) has none on the boots.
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
    // Inside a footprint: the buried part of the hero, plus ordinary cover on the ground at
    // the soles; never cover on the hero's body or a bank up its legs.
    float groundAtSoles = 1.0 - smoothstep(1.5, 4.0, surfPos.z - soleZ);
    float covOut = max(top, wall);
    float covIn = max(buried, top * groundAtSoles);
    float cov = lerp(covOut, covIn, inHero) * (1.0 - 0.25 * tread) * churnGaps;
    solid = max(lerp(solid, max(buried, solid * groundAtSoles), inHero), 0.0);
    if (max(cov, solid) <= 0.001) return baseColor;

    if (preset == 3) // damp ground fog
        return lerp(baseColor, baseColor * 0.85, cov * 0.82);

    float3 coatAlbedo = thinColor.rgb;
    if (preset == 1 || preset == 2) coatAlbedo = float3(0.76, 0.62, 0.42); // desert sand/dust
    else if (preset == 6) coatAlbedo = float3(0.92, 0.94, 0.97);           // snow
    else if (preset == 4) coatAlbedo = float3(0.28, 0.26, 0.25);           // ash

    // The game's light on this surface, read from its luma against an average ground
    // albedo, so shadows, lamps and dusk still read through the cover; a little of the
    // light's colour carries over too.
    // lumaAround averages a few pixels, so the ground's own fine texture and painted
    // markings do not print through the cover; broad shadows and lamps still do.
    // The light on the ground, read from the frame over a 16 px neighbourhood: wide enough
    // that paving, grout and painted lines do not print through the cover. Read only here,
    // after every early return, so uncoated pixels never pay for it.
    // Only neighbours on this pixel's own surface count: each tap's depth is checked against
    // the depth this surface would have there (depthPlane), so a hero, a trooper or a prop
    // standing in front of or behind the ground never lends it light. Read blind, every
    // silhouette drew two pale rings (8 and 16 px out) on the cover around it. A pixel whose
    // neighbours all lie elsewhere falls back to its own colour.
    float linRef = max(cameraPos.w > 0.5 ? depth : 1.0 - depth, 1e-7);
    float3 colorAround = baseColor * 0.5;
    float aroundW = 0.5;
    [unroll] for (int k = 0; k < 12; ++k) {
        float ang = k * 0.5235988 + (k & 1) * 0.26;
        float rad = (k & 1) ? 16.0 : 8.0;
        float2 off = float2(cos(ang), sin(ang)) * rad;
        // Depth and colour are both read at the nearest whole pixel, where the surface's
        // depth is predicted: a filtered colour tap beside an outline would blend the
        // object's colour in while its depth still read as ground.
        float2 offPx = floor(off + 0.5);
        float dTap = ReadDepthPx(px + offPx);
        // The miss is relative (about the fraction of the distance the tap lies off this
        // surface), less what 24-bit depth steps can add over 16 px (2.5e-6).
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

    float2 wdir = coatingInfo.z > 1.0 ? windTime.xy / coatingInfo.z : float2(1.0, 0.0);
    float2 perp = float2(-wdir.y, wdir.x);
    float shadeMul = 1.0;
    float3 add = float3(0.0, 0.0, 0.0);
    if (preset == 6) {
        // Snow: soft undulation and a cool shade in low light. (No sparkle specks: they read
        // as white dots stuck to the ground.)
        shadeMul = 0.95 + 0.1 * ValueNoise3(float3(surfPos.xy * 0.02, 1.0));
        lightTint *= lerp(float3(0.86, 0.92, 1.06), float3(1.0, 1.0, 1.0), saturate(light));
    } else if (preset == 1 || preset == 2) {
        // Sand: low ripples across the wind, lit on their sun-facing side, uneven in
        // strength and gone before they would shimmer.
        // Two crossing, skewed trains at short wavelengths: one even cosine read as
        // corrugated steps up close.
        float warp = Fbm3(float3(surfPos.xy * 0.008, 2.0)) * 9.0;
        float p1 = dot(surfPos.xy, wdir) / 5.5 + warp;
        float p2 = dot(surfPos.xy, normalize(wdir + perp * 0.35)) / 7.3 + warp * 0.6;
        float wave = 0.6 * sin(6.2831853 * p1 + 0.5 * sin(6.2831853 * p1)) +
                     0.4 * sin(6.2831853 * p2);
        float sunAlong = dot(normalize(sunDir.xy + 1e-4), wdir);
        float ripple = (1.0 - saturate((footprint - 0.15) / 0.45)) *
                       smoothstep(0.3, 0.65, Fbm3(float3(surfPos.xy * 0.006, 9.0)));
        shadeMul = 1.0 + 0.04 * wave * sunAlong * ripple * upMask +
                   0.1 * (Fbm3(float3(surfPos.xy * 0.015, 4.0)) - 0.5);
    } else if (preset == 4) {
        // Ash: soft dark flecks over a blotchy layer.
        float fleck = RoundSpeck(surfPos, 5.0, 0.25, footprint, 29.0);
        shadeMul = lerp(1.0, 0.6, fleck) * (0.9 + 0.2 * Fbm3(float3(surfPos.xy * 0.02, 6.0)));
    }

    // Spindrift: where the wind runs fast, soft bands of snow or sand skim over the cover.
    if ((preset == 6 || preset == 1 || preset == 2) && upMask > 0.0 && OnMap(uv)) {
        float speed = length(fluidState.SampleLevel(linearClamp, uv, 0).xy);
        float gust = saturate((speed - 120.0) / 380.0);
        if (gust > 0.01) {
            // The streaks travel with the steady wind; the local speed only sets their
            // strength. Advecting by the local speed (time x speed is ~1e5 u minutes into a
            // replay) squeezed the noise into hair-thin lines along the speed contours.
            float travel = windTime.z * coatingInfo.z * 0.9 * 0.006; // ~4e3 at 30 min: fine
            float3 q = float3(dot(surfPos.xy, wdir) * 0.006 - travel,
                              dot(surfPos.xy, perp) * 0.02, windTime.z * 0.4);
            float streak = smoothstep(0.5, 0.8, Fbm3(q));
            // Stronger over lee drifts (the crests the wind lifts snow off), a little fainter
            // elsewhere: spindrift kept on the cover itself, never a sheet over the ground.
            float lee = smoothstep(1.3, 1.8, lerp(1.0, DriftAt(MapUV(surfPos.xy - wdir * 25.0)),
                                                    DriftShaping()));
            add += coatAlbedo * light * streak * gust * (0.18 + 0.14 * lee) * upMask;
        }
    }


    // Tracks have height: pressed down in the middle, a low rim at the shoulders. Its slope
    // lights the rims facing the sun and darkens the hollows' far sides, as much as the
    // game's own light here says the spot is sunlit (never inventing sun in a shadow).
    float blanket = BlanketDepth(preset, amount) * upMask * open * slopeTaper;
    if (blanket > 0.3 && (trail.x > 0.001 || trail.z > 0.001)) {
        // Slopes are measured over at least what a pixel covers on the ground, which
        // stretches at grazing views; a narrower step drew thin flickering rim lines.
        float e = max(1.5, footprint / max(viewDir.z, 0.15));
        float3 hxp = TrailAt(trailPos + float3(e, 0.0, 0.0));
        float3 hxm = TrailAt(trailPos - float3(e, 0.0, 0.0));
        float3 hyp = TrailAt(trailPos + float3(0.0, e, 0.0));
        float3 hym = TrailAt(trailPos - float3(0.0, e, 0.0));
        // Height relative to untouched cover, in world units.
        float hx = ((-0.6 * hxp.x + 0.25 * hxp.z) - (-0.6 * hxm.x + 0.25 * hxm.z)) * blanket;
        float hy = ((-0.6 * hyp.x + 0.25 * hyp.z) - (-0.6 * hym.x + 0.25 * hym.z)) * blanket;
        float3 n = normalize(surfNormal + float3(-hx, -hy, 0.0) / (2.0 * e));
        float3 sun = normalize(sunDir.xyz);
        float flatLit = max(dot(surfNormal, sun), 0.15);
        float sunFrac = smoothstep(0.45, 0.9, light);
        float relief = clamp(saturate(dot(n, sun)) / flatLit, 0.35, 1.6);
        float grazeEase = smoothstep(0.08, 0.3, viewDir.z);
        shadeMul *= lerp(1.0, relief, 0.8 * sunFrac * grazeEase);
        // A rim between this point and the sun shades it, a little cooler (sky-lit).
        float shadowed = smoothstep(0.0, 1.5, rimOcc) * sunFrac * grazeEase;
        shadeMul *= lerp(1.0, 0.62, shadowed);
        lightTint *= lerp(float3(1.0, 1.0, 1.0), float3(0.9, 0.95, 1.06), shadowed);
    }
    float3 coated = coatAlbedo * light * lightTint * shadeMul + add;
    // Packed snow and churned sand scatter less light than a fresh, loose surface.
    // A faint raised rim where the shoulder was pushed aside catches a little more light.
    float rim = saturate(tread * (1.0 - tread) * 4.0) * (1.0 - tread);
    coated *= lerp(1.0, (preset == 6) ? 0.9 : 0.92, tread) * (1.0 + 0.08 * rim) *
              (1.0 + churn * (lumps - 0.5) * 0.25);
    return lerp(baseColor, coated, saturate(max(cov * 0.9, solid)));
#endif
}


// Evaluates volumetric extinction and local scatter tint at world point q.
float SampleVolumeAt(float3 q, float floorZ, bool noisy, out float3 outTint, out float outLoad) {
    outTint = thinColor.rgb;
    outLoad = 0.0;

    float2 uv = MapUV(q.xy);
    if (!OnMap(uv)) return 0.0;

    int preset = int(styleA.x + 0.5);
    float4 air = fluidState.SampleLevel(linearClamp, uv, 0);
    // Do not render global weather fog/sand inside solid building interiors;
    // standalone plumes (preset == 0) and localized fog volumes stay independent.
    bool solidInterior = preset > 0 && air.w > 0.65;

    float intensity = styleA.y;
    float ceilH = max(styleA.z, 24.0);
    float densScale = styleA.w;
    float wisps = styleB.x;

    float h = q.z - floorZ;
    float sigma = 0.0;
    float3 tintAccum = float3(0.0, 0.0, 0.0);
    float tintWeight = 0.0;

    // 1) Global wind-fluid volume (Sandstorm / DustHaze / GroundFog / Ash / Rain / Snow)
    // Every profile below fades to zero by kVolumeTop * ceilH, so this cull never cuts visible density.
    if (!solidInterior && h >= -18.0 && h <= ceilH * kVolumeTop) {
        float carried = max(air.z, 0.0);
        float open = SampleOpenness(uv);
        bool clearIndoors = qualityInfo.y > 0.5;
        float roofAllow = clearIndoors ? smoothstep(0.08, 0.55, open) : lerp(0.18, 1.0, open);

        if (preset == 3) {
            // Ground Fog: dense floor-hugging undulating blanket parted by wakes/wind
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
            // Gust-driven sandstorm / dust / ash / snow / rain spray
            float load = carried * 1.35;
            if (load > 0.005) {
                float d = min(load, 2.6);
                float n = noisy ? SampleGustNoise3D(q, air.xy, 520.0, 2.0) : 0.5;
                // Billow the top surface with the gust noise so it never reads as a flat slab.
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

    // 2) First-class World-Placed 3D Directional Emitter Plumes (EMITTERS = 16)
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

    // 3) Localized SDF Fog Volumes (L3-11: oriented box / sphere, edge & height falloff)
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

// One thread per (map cell, height slice): the same three sun taps the march used, for a
// point at height h above a floor at Z = 0 (the taps only depend on height above that floor).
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


// Kick-up: snow, sand or dust thrown up behind running heroes rises over about a second,
// leans with the wind and settles within two. Read from the kick map, so it is the same at
// every replay time. A march through the low layer of air over the floor the puffs lie on:
// rgb puff light (premultiplied), a its coverage.
static const float kKickLife = 2.0;  // seconds a puff lives
static const float kKickTop = 44.0;  // how high the oldest puffs stand over their floor
static const float kKickLean = 1.2;  // seconds of (capped) wind a puff's top leans downwind
static const float kKickCover = 0.85; // the most a ray through any length of puffs is covered
static const float kKickDepth = 36.0; // the most cloud along a ray that adds to its cover (u)
static const int kKickCells = 64;    // the near map: cells of 32 u
static const int kKickFarCells = 8;  // the far map: cells of 256 u
// Steps over the ground on each map: under a cell, less the kick map's filter reach.
static const float kKickStride = 28.0;
static const float kKickFarStride = 220.0;

float KickAge(float2 xy) {
    float2 uv = (xy - TrailOrigin(gCamPos)) / kTrailSpan;
    if (any(uv <= 0.0) || any(uv >= 1.0))
        return 1e9;
    return windTime.z - kickMap.SampleLevel(linearClamp, float2(uv.x, 1.0 - uv.y), 0);
}

// The age of the latest kick anywhere within a cell of xy on the near map (32 u) or the
// far map (256 u): no kick fresher than this lies within that distance.
float KickNearAge(float2 xy, bool wide) {
    float2 uv = (xy - TrailOrigin(gCamPos)) / kTrailSpan;
    if (any(uv <= 0.0) || any(uv >= 1.0))
        return 1e9;
    int cells = wide ? kKickFarCells : kKickCells;
    int3 c = int3(clamp(int2(float2(uv.x, 1.0 - uv.y) * cells), 0, cells - 1), 0);
    return windTime.z - (wide ? kickFar.Load(c) : kickNear.Load(c));
}

// The near map: per 32 u cell the latest kick in the 3 x 3 cells around it.
float KickPoolPS(FullscreenVSOut i) : SV_Target {
    int cell = int(kTrailTexels) / kKickCells;
    int2 first = int2(i.pos.xy) * cell - cell;
    float latest = -1.0e30;
    [loop] for (int y = 0; y < 3 * cell; y += 2) {
        [loop] for (int x = 0; x < 3 * cell; x += 2) {
            // One Gather reads the 2 x 2 texels sharing this corner.
            float4 g = kickMap.GatherRed(linearClamp, (float2(first + int2(x, y)) + 1.0) / kTrailTexels);
            latest = max(latest, max(max(g.x, g.y), max(g.z, g.w)));
        }
    }
    return latest;
}

// The far map: per 256 u cell the latest kick in the 3 x 3 cells around it, from the near
// map (whose own reach only widens it).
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
    // Wet ground: running heroes kick small water splashes (wetInfo.z) instead.
    bool splash = wetInfo.z > 0.5;
    if (!splash &&
        (trailInfo.x < 1.5 || !(preset == 6 || preset == 1 || preset == 2) || coat <= 0.001))
        return none;
    // A puff leans downwind with height, 36 u at its top (kKickLean): followed at the full
    // wind, a puff showed only where the place it was looked up happened to lie on the track
    // (thin upright streaks, and one detached blob in a storm). `drift` is the middle of
    // that lean, for the searches below.
    float2 wind = windTime.xy * 0.5;
    wind *= min(1.0, 30.0 / max(length(wind), 1e-3));
    float2 drift = wind * (0.5 * kKickLean);
    // Is a fresh kick anywhere near this view ray? Steps over the far map, each no longer
    // than the reach the map vouches for. Most rays end here, after a read or two of an
    // 8 x 8 map.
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
    // The layer of air puffs can be in: from the floor under the air just in front of what
    // the view hits (never the hit surface's own floor: a stair, a table or a post behind a
    // puff then cut the puff to its own outline) to the puffs' top above it, with room for a
    // curb's step either way. The view ray is followed wherever it lies in that layer, so a
    // puff reads the same against the ground, a wall, a hero or the sky behind it.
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
    // Which stretch of it has a fresh kick near: steps over the near map where the far map
    // says one may be (asked again every fourth step), long steps where it says none is.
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
    // Lit as the air is, darker under a roof (read once, at the middle of the stretch).
    float3 pMid = gCamPos + rayDir * (0.5 * (tA + tB));
    float3 lightCol = (ambientColor.rgb * 1.25 + sunColor.rgb * 0.55) *
                      RoofShadowAt(MapUV(pMid.xy), pMid.z);
    // The floor under the puffs, read at the two ends of the stretch and taken as straight
    // between them (a stretch is a few steps long; over stairs it is their ramp).
    float floorA = SampleFloorBelowSmooth(gCamPos + rayDir * tA);
    float floorB = SampleFloorBelowSmooth(gCamPos + rayDir * tB);
    // A thin dusting throws up thin puffs: full strength from a third of full cover.
    float strength = splash ? 0.06 * saturate(wetInfo.x)
                            : 0.11 * styleA.y * saturate(coat * 3.0);
    float tau = 0.0, inside = 0.0;
    // Steps of 4 u, longer where the stretch is long; on a grid fixed along the ray and
    // shifted per pixel (as the haze march is), so what a step misses shows as fine grain
    // instead of terraces. Exports take twice as many, half as long.
    bool fine = styleB.z > 100.0;
    int kMax = fine ? 48 : 24;
    float dt = max(fine ? 2.0 : 4.0, (tB - tA) / kMax);
    float tGrid = (floor(tA / dt) + Hash3(float3(px, 47.3))) * dt;
    [loop] for (int k = 0; k <= kMax; ++k) {
        float t = tGrid + k * dt;
        if (t >= tB)
            break;
        float3 q = gCamPos + rayDir * t;
        // Height over the floor under the puff itself.
        float h = q.z - lerp(floorA, floorB, saturate((t - tA) / (tB - tA)));
        // The kick this air came from: straight below at the ground, further upwind the
        // higher it has risen. One read, so the cloud is the track's own soft footprint
        // sheared over, as smooth across the track as the footprint is. (Looked up by a
        // first guess of its age instead, the place read moved 30 u per second of that
        // guess: the footprint's 16 u shoulder was squeezed into 2 u on the upwind side,
        // and a camera looking along the run saw that as a ruled line down the frame.)
        float age = KickAge(q.xy - wind * (kKickLean * saturate(h / (kKickTop + 6.0))));
        if (age < 0.0 || age >= kKickLife)
            continue;
        float top = 6.0 + kKickTop * sqrt(age / kKickLife);
        float shape = smoothstep(-2.0, 3.0, h) * (1.0 - smoothstep(top * 0.45, top, h));
        if (shape <= 0.0)
            continue;
        // Billows: thinner and thicker, never holes (cut to nothing, the noise's cells showed
        // as a row of dark dots along the run).
        float n = gustNoise3D.SampleLevel(linearWrap, float3(q.xy / 72.0, q.z / 44.0 + windTime.z * 0.6), 0);
        float billow = lerp(0.3, 1.0, smoothstep(0.2, 0.7, n));
        // Fading out over the last part of its life (and so toward the footprint's edge,
        // which reads as older), with distance, and right in front of the lens (a camera
        // following a runner sits inside the trail), so nothing about a puff ends at an edge.
        float fade = (1.0 - smoothstep(0.25 * kKickLife, kKickLife, age)) *
                     (1.0 - smoothstep(1100.0, 1500.0, t)) * smoothstep(16.0, 96.0, t);
        tau += shape * exp(-age * 1.1) * fade * billow * strength * dt;
        inside += shape * fade * dt;
    }
    // A ray looking along a run lies in the trail for hundreds of units, where one across it
    // passes through 30 or 40. Summed over all of that, the faintest fringe of the trail was
    // already full cover, and the trail a solid slab with a firm edge. So a ray counts at
    // most kKickDepth of cloud, at the mean density of all it passed through: along the run
    // the trail then shows the same soft cross-section it has from the side. Coverage also
    // levels off at kKickCover, so it is never solid.
    tau *= kKickDepth / max(inside, kKickDepth);
    float cover = kKickCover * (1.0 - exp(-tau / kKickCover));
    return float4(albedo * lightCol * cover, cover);
}

// The volumetric march along one view ray: rgb in-scattered light, a transmittance.
float4 MarchRay(float2 px, float3 rayDir, float hitDist, float stepScale) {
    float maxDist = windTime.w;
    // Volumetric raymarch front-to-back
    int steps = clamp(int(styleB.z * stepScale + 0.5), 16, 128);
    // Per-pixel white noise breaks the step bands into fine grain. Interleaved-gradient
    // noise lined up with the per-cell step schedule and drew contour lines over bright
    // ground cover.
    float jitter = Hash3(float3(px, 91.7));
    float3 sun = normalize(sunDir.xyz);
    float phase = 0.45 + 0.55 * saturate(PhaseHG(dot(rayDir, sun), 0.52) * 3.2);
    float reach = max(max(styleA.z, 32.0) * kVolumeTop, volumeBounds.z);
    float climb = max(abs(rayDir.z), 0.02);

    float3 scatter = float3(0.0, 0.0, 0.0);
    float trans = 1.0;
    float t = 12.0;

    // Clip the ray to where weather can exist: the map footprint and the height band from
    // the lowest floor to the highest floor plus the volume reach. Density is zero outside,
    // so ending (or starting) the march there changes nothing that can be seen.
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

    // Step schedule: dt = 6 + g * t grows with distance (fine near the camera). g is solved
    // per ray so the steps exactly cover the clipped span; short rays get g = 0 and stop early
    // in fine steps. Without this, 64 steps ended near 950 u and distant haze cut off hard.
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
        // Never fall short of the span: the floor refinement above may spend steps early.
        dt = max(dt, (tEnd - t) / float(steps - s));
        dt = min(dt, tEnd - t);
        if (dt <= 0.25) break;

        float3 q = gCamPos + rayDir * (t + dt * jitter);
        t += dt;

        float3 albedo;
        float load;
        float sigma = SampleVolumeAt(q, floorHere, true, albedo, load);
        if (sigma <= 1e-5) continue;

        // Soft distance fade over last 15% of maxDist
        float distFade = 1.0 - smoothstep(maxDist * 0.85, maxDist, t);
        sigma *= distFade;
        if (sigma <= 1e-5) continue;

        // Soft roof/building shadow from topsMap + 3-tap self-shadow toward sun
        float2 quv = MapUV(q.xy);
        float roofShadow = RoofShadowAt(quv, q.z);

        // The three sun taps depend only on map position and height above this floor, so
        // they come from the per-frame bake (BakeSunCS) in one fetch.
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

// Everything in the air along one view ray, in front of what it hits: the kick-up puffs,
// then the haze over them. rgb the light they add (premultiplied), a what shows through.
// Volumetric plumes (world-placed emitters) are marched even with no preset haze, so a
// Stage plume shows with the weather off.
bool PlumesOn() {
#if ENV_PLUMES
    return (sunColor.w > 0.5 && styleB.w > 0.5) || (fogInfo.x > 0.5);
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

// ---- Colour-guided anti-halo edge splitting ----
// Approximate view distance from device depth (monotonic; near clip in ambientColor.w, far
// clip in thinColor.w).
float LinearizeDepth(float d) {
    float nearZ = max(ambientColor.w, 1e-3);
    float farZ = max(thinColor.w, nearZ + 1.0);
    if (cameraPos.w > 0.5)
        return (nearZ * farZ) / max(nearZ + d * (farZ - nearZ), 1e-6); // reversed-Z
    return (nearZ * farZ) / max(farZ - d * (farZ - nearZ), 1e-6);
}

// Symmetric relative distance between two view distances, 0..1.
float SymRelDepth(float zA, float zB) {
    return abs(zA - zB) / max(max(zA, zB), 1.0);
}

// Perceptual colour distance: Reinhard-compressed Rec.709 luma plus compressed RGB, so a dark
// hero on bright mist and an iso-luminant hue edge both separate, and HDR values stay bounded.
float ColorDistSq(float3 cA, float3 cB) {
    float lA = dot(cA, float3(0.2126, 0.7152, 0.0722));
    float lB = dot(cB, float3(0.2126, 0.7152, 0.0722));
    float3 tA = cA / (1.0 + max(lA, 0.0));
    float3 tB = cB / (1.0 + max(lB, 0.0));
    float dl = (lA / (1.0 + max(lA, 0.0))) - (lB / (1.0 + max(lB, 0.0)));
    float3 dc = tA - tB;
    return dl * dl + 0.65 * dot(dc, dc);
}

// Output pixels per depth texel along x and y (1 at native depth).
float2 DepthTexelStep() {
    uint dw, dh;
    sceneDepth.GetDimensions(dw, dh);
    return max(float2(1.0, 1.0), ceil(screenInfo.xy / float2(max(dw, 1u), max(dh, 1u))));
}

// How much this pixel sits on a depth silhouette, 0..1, from the second difference of device
// depth one depth texel either way. Device depth is affine across any flat surface, so a
// floor, wall or ramp at any angle reads 0 and its painted lines never split; a silhouette,
// corner or pole reads 1. Also returns the four neighbours' depths.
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

// Above 1080p (live): rebuild this pixel's air from the four nearest half-resolution
// samples, weighted by distance, depth similarity and (on silhouettes) colour similarity.
// Returns false when a neighbour sits across a steep depth edge (or sky boundary), or when
// every neighbour was split away; the caller then marches the pixel at full resolution, so
// silhouettes stay exact.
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
        // Steep outlines and the sky's edge: exact full-resolution march.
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
            // Hard split across a silhouette's colour boundary, soft weight elsewhere.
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
    float3 sceneHere = baseColor; // before coating: what the colour guide compares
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
        surfPos = WorldFromPixelDepth(px, depth);
        hitDist = min(length(surfPos - gCamPos), maxDist);
#if ENV_COAT_SOLID || ENV_COAT_WET
        // The depth-normal reconstruction (8 depth loads) runs only where coating can show:
        // coating on and grown, and open sky above the surface.
        // Wall feet stand in their own wall's cell, so pixels near the street qualify too.
        float2 suv = MapUV(surfPos.xy);
        if (hasHaze && sunDir.w > 0.5 && styleB.y * coatingInfo.x > 0.001 &&
            (SkyOpenAt(suv, surfPos.z) > 0.001 ||
             (OnMap(suv) && surfPos.z - streetZMap.SampleLevel(linearClamp, suv, 0) < 64.0))) {
            float cavity;
            float3 depthPlane;
            float3 surfNormal = CoatingBaseNormal(px, depth, surfPos, -rayDir, cavity, depthPlane);
            // On a floor the map knows, the ground takes the map's own smooth slope:
            // depth-built normals tilt on the rows where the game's depth steps (arcs round
            // the camera), and snapping to straight up against one height per cell switched
            // on and off in cell-sized bands across ramps.
            // Two-sided differences 11 u either way: a one-sided one shifted every slope and
            // taper half a cell toward +x and +y.
            float fz = surfPos.z, fxp = fz, fxm = fz, fyp = fz, fym = fz;
            [branch] if (surfNormal.z > 0.28) {
                fz = SampleFloorBelowSmooth(surfPos);
                fxp = fxm = fyp = fym = fz;
                // Off the map's floors the slope's lerp weight is exactly 0 (onFloor).
                [branch] if (abs(surfPos.z - fz) < 27.0) {
                    fxp = SampleFloorBelowSmooth(surfPos + float3(11.0, 0.0, 0.0));
                    fxm = SampleFloorBelowSmooth(surfPos - float3(11.0, 0.0, 0.0));
                    fyp = SampleFloorBelowSmooth(surfPos + float3(0.0, 11.0, 0.0));
                    fym = SampleFloorBelowSmooth(surfPos - float3(0.0, 11.0, 0.0));
                }
            }
            // A ramp's gentle slope is trusted; a ledge or curb drop within a cell is not a
            // slope, so there the ground stays level.
            float relief = abs(fxp - fxm) + abs(fyp - fym);
            float trust = 1.0 - smoothstep(8.0, 16.0, relief);
            float3 mapN = normalize(float3((fxm - fxp) * trust, (fym - fyp) * trust, 22.0));
            // The blanket thins where the floor changes fast (curbs, stairs, ledges), so their
            // edges stay readable as rounded, snowed-over shapes.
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
        // Wet ground (off at 0: nothing below runs, the legacy pass exactly).
        [branch] if (wetInfo.x > 0.0) {
            float wetCavity;
            float3 wetPlane;
            float3 wetNormal = CoatingBaseNormal(px, depth, surfPos, -rayDir, wetCavity, wetPlane);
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
                    // The nearest of the four neighbours (largest reversed-Z depth).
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
                        // The pixel's colour is the foreground's, not the background's.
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

// The air at half resolution (above 1080p, live): one sample per 2x2 block, at its top-left
// full-resolution pixel. Marched in shorter steps than a full-resolution pixel takes: the
// march's per-pixel grain is spread over four pixels here, and would show coarser.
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
