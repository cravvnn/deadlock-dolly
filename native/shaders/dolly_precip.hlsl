// Precipitation particles (PrecipitationRendererDX11). LOOK selects the particle look;
// only the shipped look is embedded at build time, the others compile on demand.

static const uint KIND_SNOW = 1, KIND_RAIN = 2, KIND_SAND = 3, KIND_ASH = 4;

cbuffer PrecipConstants : register(b0) {
    row_major float4x4 viewProj;
    row_major float4x4 invViewProj;
    float4 cameraPos;    // xyz world, w 1 if reversed-Z
    float4 cameraRight;  // xyz, w kind
    float4 cameraUp;     // xyz, w seed (as uint bits)
    float4 screenInfo;   // x width, y height, z 1/width, w 1/height
    float4 gridWindow;   // xy origin, zw 1/span
    float4 timeWind;     // x time (s, wrapped), y 1 = camera from gpuView, zw steady wind
    float4 volume;       // x box size, y box height, z height ceiling, w sand life (s)
    float4 kindA;        // x fall speed, y speed jitter, z size, w streak exposure (s)
    float4 kindB;        // x wind follow, y sway (u), z opacity, w ember fraction
    float4 albedo;       // rgb, w near fade (u)
    float4 sunDir;
    float4 sunColor;
    float4 ambientColor;
    float4 lookA;        // x haze extinction (1/u), y exposure scale, z streak aspect cap, w fine share
    float4 lookFog;      // rgb haze albedo far particles dissolve into, w fine size (of kindA.z)
    float4 lookB;        // x fine opacity, y big opacity, z faintest streak, w opacity
    float4 qualityInfo;  // x 1 = high quality, y 1 = sceneColor bound, z focusDist (u), w dofAperture
};

Texture2D<float> sceneDepth : register(t0);
Texture2D<float4> fluidState : register(t1); // xy velocity (u/s), z carried density, w solid
Texture2D<float> topsMap : register(t2);
Texture2D<float> streetZMap : register(t3);
struct ViewData {
    row_major float4x4 viewProj;    // without TAA jitter, for drawing
    row_major float4x4 invViewProj; // with the frame's jitter, matching its depth
    float4 cameraPos;               // xyz world, w 1 when a valid view was found
    float4 right;
    float4 up;
};
StructuredBuffer<ViewData> gpuView : register(t4);
Texture2D<float4> sceneColor : register(t5);

static float4x4 gViewProj, gInvViewProj;
static float3 gCamPos, gRight, gUp;

// The camera comes from the constant buffer, or (timeWind.y) from a view the GPU built
// for this exact frame. Returns false when that frame had no valid view.
bool LoadView() {
    if (timeWind.y > 0.5) {
        ViewData v = gpuView[0];
        gViewProj = v.viewProj;
        gInvViewProj = v.invViewProj;
        gCamPos = v.cameraPos.xyz;
        gRight = v.right.xyz;
        gUp = v.up.xyz;
        return v.cameraPos.w > 0.5;
    }
    gViewProj = viewProj;
    gInvViewProj = invViewProj;
    gCamPos = cameraPos.xyz;
    gRight = cameraRight.xyz;
    gUp = cameraUp.xyz;
    return true;
}
SamplerState linearClamp : register(s0);

uint Pcg(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float Rand(uint a, uint b, uint c) {
    return float(Pcg(a ^ Pcg(b ^ Pcg(c)))) * (1.0 / 4294967296.0);
}

float2 MapUV(float2 xy) { return (xy - gridWindow.xy) * gridWindow.zw; }
bool OnMap(float2 uv) { return all(uv >= 0.0) && all(uv <= 1.0); }

float LoadMap(Texture2D<float> tex, float2 uv) {
    uint w, h;
    tex.GetDimensions(w, h);
    int2 q = clamp(int2(floor(uv * float2(w, h))), int2(0, 0), int2(w - 1, h - 1));
    return tex.Load(int3(q, 0));
}

// Horizontal wind at a point: the fluid near the street, the steady wind higher up.
float2 WindAt(float3 p, out float carried) {
    float2 uv = MapUV(p.xy);
    carried = 0.3;
    if (!OnMap(uv)) return timeWind.zw;
    float4 f = fluidState.SampleLevel(linearClamp, uv, 0);
    carried = f.z;
    float street = streetZMap.SampleLevel(linearClamp, uv, 0);
    float high = saturate((p.z - street - volume.z) / 400.0);
    return lerp(f.xy, timeWind.zw, high);
}

float Wrap(float v, float center, float size) {
    float lo = center - 0.5 * size;
    return lo + (v - lo) - size * floor((v - lo) / size);
}

struct VSOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;     // x along streak in flake radii, y across (-1..1) [Look 3: localPx]
    float3 shape : TEXCOORD1;  // x streak length in radii, y view distance, z alpha
    float3 color : COLOR0;
#if LOOK >= 1
    float2 fx : TEXCOORD2;     // x near-lens softness, y 1 for the styled (non-rain) shape
#endif
#if LOOK >= 3
    float4 opt : TEXCOORD3;    // x basePx, y cocPx, z halfStreakPx, w rotZ
    float4 facet : TEXCOORD4;  // x tumblePhase, y facetCatch, z kind, w miscSeed
#endif
};

#if LOOK >= 3
// Analytical divergence-free 3D curl-eddy turbulence for organic swirling flakes & embers.
float3 CurlEddy(float3 p, float t) {
    float3 q = p * 0.0085 + float3(t * 0.22, -t * 0.17, t * 0.13);
    float sx = sin(q.y * 1.7 + cos(q.z * 1.3 + t * 0.4));
    float sy = sin(q.z * 1.6 + cos(q.x * 1.4 - t * 0.35));
    float sz = sin(q.x * 1.5 + cos(q.y * 1.2 + t * 0.3));
    float3 q2 = p * 0.019 - float3(t * 0.31, t * 0.27, -t * 0.19);
    float hx = cos(q2.y * 2.1 - q2.z * 1.7);
    float hy = cos(q2.z * 2.0 - q2.x * 1.8);
    float hz = cos(q2.x * 1.9 - q2.y * 2.2);
    return float3(sx + 0.45 * hx, sy + 0.45 * hy, sz + 0.45 * hz);
}
#endif


VSOut PrecipVS(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VSOut o;
    o.pos = float4(0.0, 0.0, -2.0, 1.0); // outside the clip volume
    o.uv = float2(0.0, 0.0);
    o.shape = float3(0.0, 0.0, 0.0);
    o.color = float3(0.0, 0.0, 0.0);
#if LOOK >= 1
    o.fx = float2(0.0, 0.0);
#endif
#if LOOK >= 3
    o.opt = float4(0.0, 0.0, 0.0, 0.0);
    o.facet = float4(0.0, 0.0, 0.0, 0.0);
#endif
    if (!LoadView())
        return o;

    uint kind = uint(cameraRight.w + 0.5);
    uint seed = asuint(cameraUp.w);
    float B = volume.x, H = volume.y;
    float t = timeWind.x;
    float r0 = Rand(iid, seed, 11u), r1 = Rand(iid, seed, 23u);
    float r2 = Rand(iid, seed, 37u), r3 = Rand(iid, seed, 53u);
#if LOOK >= 1
    bool isSand = kind == KIND_SAND;
    bool styled = kind != KIND_RAIN;
    float r4 = Rand(iid, seed, 71u), r5 = Rand(iid, seed, 89u);
    float r6 = Rand(iid, seed, 149u), r7 = Rand(iid, seed, 163u);
    float sizeMul = lerp(0.7, 1.3, r3), speedMul = 1.0, fallMul = 1.0, alphaMul = 1.0;
    float sandVz = 0.0;
    bool fine = false;
    if (styled) {
        // Sizes: the sum of three hashes is close to a bell curve, so its exponential is a
        // log-normal spread: most flakes small, a few several times larger.
        float g = clamp((r3 + r4 + Rand(iid, seed, 97u)) * 2.0 - 3.0, -2.0, 2.2);
        sizeMul = exp2(0.75 * g - 0.25);
        alphaMul = lookB.w * lerp(0.55, 1.0, Rand(iid, seed, 131u));
#if LOOK >= 2
        fine = Rand(iid, seed, 113u) < lookA.w;
        if (fine) {
            sizeMul = lookFog.w * lerp(isSand ? 0.55 : 0.7, isSand ? 1.45 : 1.4, r4);
            alphaMul *= lookB.x;
        } else {
            if (isSand) sizeMul *= lerp(0.75, 1.35, r6);
            alphaMul *= lookB.y;
        }
#endif
        speedMul = lerp(0.72, 1.28, r5);
        fallMul = lerp(0.8, 1.25, saturate((sizeMul - 0.3) / 1.7)); // big flakes fall faster
    }
#endif

    float3 p;
    float age, lifeFrac, fall = 0.0;
    uint cycle;
    if (kind == KIND_SAND) {
        float life = volume.w * lerp(0.7, 1.3, r0);
        float u = t / life + r1;
        cycle = uint(floor(u));
        lifeFrac = frac(u);
        age = lifeFrac * life;
        p = float3(0.0, 0.0, -1.0e5); // below any roof: drift with the street-level fluid
    } else {
        fall = kindA.x * lerp(1.0 - kindA.y, 1.0 + kindA.y, r0);
#if LOOK >= 1
        fall *= fallMul;
#endif
        float offset = r1 * H;
        float z = Wrap(r2 * H * 64.0 - t * fall, gCamPos.z, H);
        float layer = (z - offset) / H;
        cycle = uint(int(floor(layer)) + 1048576);
        lifeFrac = 1.0 - frac(layer);
        age = lifeFrac * H / fall;
        p = float3(0.0, 0.0, z);
    }

    // World-anchored spawn for this cycle, then drift through the current wind field.
    float2 spawn = float2(Rand(iid, cycle, seed ^ 0x68E31DA4u), Rand(iid, cycle, seed ^ 0xB5297A4Du)) * B;
    p.xy = float2(Wrap(spawn.x, gCamPos.x, B), Wrap(spawn.y, gCamPos.y, B));
    float carried = 0.3;
    float2 vel = float2(0.0, 0.0);
    float sz = p.z;
    const int STEPS = 4;
    float dt = age / STEPS;
    [unroll] for (int s = 0; s < STEPS; ++s) {
        if (kind != KIND_SAND) p.z = sz + fall * (age - dt * (s + 0.5));
        vel = WindAt(p, carried) * kindB.x;
#if LOOK >= 1
        vel *= speedMul;
#endif
        p.xy += vel * dt;
    }
    p.z = sz;
    float sway = kindB.y * sin(t * lerp(0.6, 1.4, r3) * 2.4 + r2 * 6.2831);
#if LOOK >= 1
    if (isSand) sway *= 0.45;
#endif
    p.xy += float2(sway, sway * 0.6 * (r0 - 0.5));
#if LOOK >= 3
    float3 curlV = float3(0.0, 0.0, 0.0);
    if (kind != KIND_RAIN) {
        float3 eddy = CurlEddy(p + float3(r4 * 120.0, r5 * 120.0, r6 * 80.0), t);
        float eddyAmp = kind == KIND_ASH ? 32.0 : (isSand ? 22.0 : 24.0);
        float eddyZ = kind == KIND_ASH ? 20.0 : (isSand ? 10.0 : 12.0);
        curlV = float3(eddy.xy * eddyAmp, eddy.z * eddyZ);
        p.xy += curlV.xy * 0.45;
        if (!isSand) p.z += curlV.z * 0.35;
    }
#endif
#if LOOK >= 1
    if (styled) {
        // The streak follows the flutter too, so neighbours are not combed parallel.
        float swayRate = lerp(0.6, 1.4, r3) * 2.4;
        float swayVel = kindB.y * (isSand ? 0.45 : 1.0) * swayRate * cos(t * swayRate + r2 * 6.2831);
        vel += float2(swayVel, swayVel * 0.6 * (r0 - 0.5)) * (isSand ? 0.35 : 0.75);
    }
#endif
    p.xy = float2(Wrap(p.x, gCamPos.x, B), Wrap(p.y, gCamPos.y, B));

    float alpha = kindB.z;
#if LOOK >= 1
    alpha *= alphaMul;
#endif
    float2 uv = MapUV(p.xy);
    if (kind == KIND_SAND) {
#if LOOK >= 1
        // Saltation near the street plus suspended wind-driven grains in the camera band.
        sandVz = volume.z * 0.11 * cos(t * 2.8 + r3 * 6.2831) + (r7 - 0.5) * 26.0;
        float street = OnMap(uv) ? streetZMap.SampleLevel(linearClamp, uv, 0) : gCamPos.z - 64.0;
        if (r5 < 0.45) {
            float bandH = min(H * 0.65, 900.0);
            p.z = Wrap(r2 * bandH * 32.0 + t * 8.0 * (r7 - 0.5), gCamPos.z, bandH);
            if (p.z < street + 4.0) alpha = 0.0;
            if (OnMap(uv) && LoadMap(topsMap, uv) > p.z + 8.0) alpha = 0.0;
            alpha *= 1.0 - smoothstep(volume.z * 0.9, volume.z * 3.4, p.z - street);
            alpha *= 1.0 - smoothstep(0.36 * bandH, 0.5 * bandH, abs(p.z - gCamPos.z));
        } else {
            float heightPow = fine ? pow(max(r2, 1e-4), 1.35) : pow(max(r2, 1e-4), 1.65);
            p.z = street + 4.0 + volume.z * (heightPow * 1.15 + 0.05 * sin(t * 2.8 + r3 * 6.2831) + 0.04);
        }
        alpha *= sin(3.14159265 * lifeFrac) * saturate(0.45 + carried * 0.75);
#else
        float street = OnMap(uv) ? streetZMap.SampleLevel(linearClamp, uv, 0) : gCamPos.z - 64.0;
        p.z = street + 4.0 + volume.z * (r2 * r2 * 0.85 + 0.1 * sin(t * 3.1 + r3 * 6.2831) + 0.05);
        alpha *= sin(3.14159265 * lifeFrac) * saturate(0.2 + carried * 0.9);
#endif
        if (OnMap(uv) && fluidState.SampleLevel(linearClamp, uv, 0).w > 0.65) alpha = 0.0;
    } else {
        // Sheltered under a roof or deck, or already landed: solid lies above the flake.
        if (OnMap(uv) && LoadMap(topsMap, uv) > p.z + 8.0) alpha = 0.0;
        alpha *= smoothstep(0.0, 0.08, lifeFrac) * smoothstep(1.0, 0.9, lifeFrac);
        alpha *= 1.0 - smoothstep(0.36 * H, 0.5 * H, abs(p.z - gCamPos.z));
    }
    float3 rel = p - gCamPos;
#if LOOK >= 3
    // Smooth cylindrical radial falloff so the camera-centered spawn volume has no hard box edges.
    alpha *= 1.0 - smoothstep(0.22 * B, 0.48 * B, length(rel.xy));
#else
    alpha *= 1.0 - smoothstep(0.36 * B, 0.5 * B, max(abs(rel.x), abs(rel.y)));
#endif
    float dist = length(rel);
    alpha *= smoothstep(albedo.w, albedo.w * 3.0, dist);
    if (alpha <= 0.002) return o;

    // Motion-stretched capsule along the flake's velocity.
#if LOOK >= 3
    float3 v3 = float3(vel, kind == KIND_SAND ? sandVz : -fall) + curlV;
    float radius = kindA.z * sizeMul;
    float fogT = 1.0, nearSoft = 0.0, exposure = kindA.w;
    float4 centre = mul(gViewProj, float4(p, 1.0));
    if (centre.w <= 1.0) return o; // behind the lens
    float2 ndcCurr = centre.xy / centre.w;
    if (abs(ndcCurr.x) > 1.35 || abs(ndcCurr.y) > 1.35) return o;
    float screenW = screenInfo.x, screenH = screenInfo.y;
    float pxPerUnit = abs(mul(gViewProj, float4(gUp, 0.0)).y) / centre.w * 0.5 * screenH;
    if (styled) {
        fogT = exp(-dist * lookA.x);
        nearSoft = 1.0 - smoothstep(albedo.w * 1.5, albedo.w * 5.0, dist);
        alpha *= fogT;
        if (isSand) {
            float windBoost = lerp(0.65, 1.25, saturate(length(vel) / 360.0));
            exposure *= lookA.y * (fine ? 0.78 : 1.05) * windBoost;
        } else {
            exposure *= lookA.y * (fine ? 0.35 : 1.0);
        }
    } else {
        // Rain dissolves softly into distant haze too.
        fogT = exp(-dist * 0.00022);
        alpha *= fogT;
    }

    // Project exact 3D camera-shutter endpoints [p - v*dt/2, p + v*dt/2] to screen pixels.
    float3 p0 = p - v3 * (exposure * 0.5);
    float3 p1 = p + v3 * (exposure * 0.5);
    float4 c0 = mul(gViewProj, float4(p0, 1.0));
    float4 c1 = mul(gViewProj, float4(p1, 1.0));
    float2 s0 = (c0.xy / max(c0.w, 0.25)) * float2(screenW * 0.5, screenH * 0.5);
    float2 s1 = (c1.xy / max(c1.w, 0.25)) * float2(screenW * 0.5, screenH * 0.5);
    float2 sDelta = s1 - s0;
    float rawStreakPx = length(sDelta);
    float maxStreakPx = styled ? min(screenH * 0.16, radius * pxPerUnit * lookA.z) : (screenH * 0.22);
    float streakPx = min(rawStreakPx, max(maxStreakPx, 1.0));
    float2 streakDir = rawStreakPx > 0.25 ? (sDelta / rawStreakPx) : float2(0.0, 1.0);
    float2 perpDir = float2(-streakDir.y, streakDir.x);

    // Physical particle pixel size + analytical Circle-of-Confusion optical DoF bokeh.
    float rawPx = radius * pxPerUnit;
    float minPx = styled ? 0.72 : 0.45;
    if (rawPx < minPx) {
        // Sub-pixel attenuation keeps distant grains delicate and haze-integrated (no dense wall).
        float q = rawPx / minPx;
        alpha *= isSand ? max(pow(q, 1.25), 0.14) : (q * q);
    }
    float basePx = clamp(rawPx, minPx, styled ? 4.6 : 2.2);
    bool ember = kind == KIND_ASH && r1 > 1.0 - kindB.w;
    if (isSand) {
        basePx = min(basePx, 2.4); // fine mineral grit, never foreground tiles
    } else if (kind == KIND_ASH) {
        basePx = clamp(basePx * 0.55, 0.6, ember ? 2.0 : 3.0); // small, sharp flecks / sparks
    }
    // Only apply optical DoF blur when real DoF is active; with DoF off, snow stays crisp
    // except for a tiny gentle softness right in front of the lens (dist < 56 u).
    float cocPx = 0.0;
    if (qualityInfo.w > 0.001 && qualityInfo.z > 10.0) {
        float focusDist = qualityInfo.z;
        float aperture = qualityInfo.w;
        float nearStart = kind == KIND_SNOW ? 0.45 : 0.62;
        float farGain = kind == KIND_SNOW ? 0.12 : 1.8;
        float nearBlur = max(0.0, (focusDist * nearStart - dist) / max(dist, 32.0)) * aperture * 8.0;
        float farBlur = max(0.0, (dist - focusDist * 1.55) / max(dist * 1.15 + 360.0, 1.0)) * aperture * farGain;
        cocPx = clamp((nearBlur + farBlur) * (styled ? 1.0 : 0.12), 0.0, styled ? 5.5 : 2.0);
    } else if (kind == KIND_SNOW) {
        cocPx = (1.0 - smoothstep(18.0, 56.0, dist)) * 1.6;
    }
    if (isSand) {
        cocPx = min(cocPx * 0.08, 0.8); // no foreground bokeh orbs
    } else if (kind == KIND_ASH) {
        cocPx = min(cocPx, ember ? 1.4 : 2.2);
    }

    // Physical 1 / area energy conservation so optical bokeh stays silky & translucent.
    float refArea = max(basePx * basePx, 1.0);
    float effArea = (basePx + cocPx) * (basePx + cocPx + streakPx * 0.55);
    float energyConserv = clamp(refArea / max(effArea, refArea), styled ? 0.09 : 0.25, 1.0);
    float streakRead = lerp(1.0, styled ? 1.30 : 1.55, saturate(streakPx / 28.0));
    alpha *= energyConserv * streakRead;
    // Smaller, sharper ash flecks / sparks and thin rain needles carry more opacity so they
    // read crisply instead of vanishing.
    if (kind == KIND_ASH) alpha *= ember ? 2.2 : 1.9;
    else if (kind == KIND_RAIN) alpha *= 1.55;
    if (alpha <= 0.002) return o;

    float blurRadius = basePx + cocPx;
    // Snow's organic lobes (up to 1.21x) and feathered falloff reach past the blur radius:
    // a generous pad keeps every flake and bokeh orb inside its quad.
    float pad = kind == KIND_SNOW ? max(3.0, basePx * 0.75 + cocPx * 0.45)
                                  : max(2.4, cocPx * 0.65);
    float halfW = blurRadius + pad;
    float halfL = streakPx * 0.5 + halfW;

    static const float2 qCorners[6] = {
        float2(-1, -1), float2(1, -1), float2(1, 1),
        float2(-1, -1), float2(1, 1),  float2(-1, 1)
    };
    float2 corner = qCorners[vid];
    float2 localPx = float2(corner.x * halfL, corner.y * halfW);
    float2 offsetPx = streakDir * localPx.x + perpDir * localPx.y;
    float2 centerPx = ndcCurr * float2(screenW * 0.5, screenH * 0.5);
    float2 vertNdc = (centerPx + offsetPx) / float2(screenW * 0.5, screenH * 0.5);
    o.pos = float4(vertNdc, centre.z / centre.w, 1.0);
    o.uv = localPx;
    o.shape = float3(streakPx * 0.5, dist, alpha);
    o.fx = float2(nearSoft, styled ? 1.0 : 0.0);

    // Per-flake tumbling spin & specular facet glint (Yozora crystal/ember sparkle).
    float spinSpeed = lerp(-2.4, 2.4, r7);
    float rotZ = r4 * 6.283185 + t * spinSpeed;
    float tumblePhase = r5 * 6.283185 + t * (1.8 + r6 * 2.2);
    float facetCatch = pow(abs(cos(tumblePhase)), 4.2);
    float miscSeed = Rand(iid, seed, 199u);
    o.opt = float4(basePx, cocPx, streakPx * 0.5, rotZ);
    // z carries the kind, plus 0.25 for a glowing ember (the pixel shader rounds it off).
    o.facet = float4(tumblePhase, facetCatch, float(kind) + (ember ? 0.25 : 0.0), miscSeed);

    float3 toCam = normalize(gCamPos - p);
    float3 sun = normalize(sunDir.xyz);
    float3 light = ambientColor.rgb + sunColor.rgb * (0.35 + 0.65 * saturate(sun.z));
    float3 col = albedo.rgb * light;
    float3 veil = lookFog.rgb * light;
    if (styled) {
        if (isSand) {
            float3 paleQuartz = float3(1.16, 1.04, 0.84);
            float3 goldenSand = float3(0.96, 0.76, 0.48);
            float3 darkSilt   = float3(0.58, 0.44, 0.30);
            float3 grainAlb = r6 < 0.5 ? lerp(darkSilt, goldenSand, r6 * 2.0)
                                       : lerp(goldenSand, paleQuartz, (r6 - 0.5) * 2.0);
            float glint = (r6 > 0.70 ? 1.0 : 0.0) * (0.4 + 0.6 * facetCatch) *
                          pow(saturate(dot(-toCam, sun)), 6.0) * 0.95;
            col = grainAlb * light * lerp(0.72, 1.30, r7) + sunColor.rgb * glint;
            if (fine) col = lerp(col, veil, 0.10);
        } else if (kind == KIND_SNOW) {
            float crystalGlint = smoothstep(0.84, 0.995, miscSeed) * facetCatch * 1.45;
            col *= lerp(0.86, 1.10, r4);
            col += sunColor.rgb * crystalGlint;
            if (fine) col = lerp(col, veil, 0.10);
        } else {
            col *= lerp(0.82, 1.08, r4);
            if (fine) col = lerp(col, veil, 0.12);
        }
        col = lerp(col, veil, (1.0 - fogT) * (isSand ? 0.38 : 0.55));
    } else {
        // Glistening rain: a specular sun glint plus a cool sky sheen so each needle reads
        // crisply against dark streets and bright skies alike.
        float rainGlint = 0.25 + 0.75 * pow(saturate(dot(-toCam, sun)), 4.0);
        col = col * 1.15 + sunColor.rgb * (0.62 * rainGlint * (0.55 + 0.45 * facetCatch)) +
              ambientColor.rgb * 0.22;
    }
    if (ember) {
        float emberPulse = 0.75 + 0.65 * facetCatch;
        col = float3(2.8, 0.85, 0.22) * lerp(0.75, 1.25, r2) * emberPulse;
    }
    if (qualityInfo.y > 0.5 && qualityInfo.x > 0.5) {
        float2 suv = float2(ndcCurr.x * 0.5 + 0.5, 0.5 - ndcCurr.y * 0.5);
        if (all(suv >= 0.0) && all(suv <= 1.0)) {
            float3 envSample = sceneColor.SampleLevel(linearClamp, suv, 0).rgb;
            if (kind == KIND_SNOW) {
                // Keep snow bright and clean over dark streets/shadows; add only subtle scene tint.
                col = lerp(col, col * (0.90 + 0.22 * envSample) + envSample * 0.06, 0.14);
            } else {
                col = lerp(col, col * (0.72 + 0.65 * envSample) + envSample * 0.14, 0.22);
            }
        }
    }
    o.color = col;
    return o;
#else
#if LOOK >= 1
    float3 v3 = float3(vel, kind == KIND_SAND ? sandVz : -fall);
    float radius = kindA.z * sizeMul;
    float fogT = 1.0, nearSoft = 0.0, exposure = kindA.w;
    float4 centre = float4(0.0, 0.0, 0.0, 1.0);
    if (styled) {
        centre = mul(gViewProj, float4(p, 1.0));
        if (centre.w <= 1.0) return o; // behind the lens
        // Far particles dissolve into the haze; near the lens they go large, soft and faint.
        fogT = exp(-dist * lookA.x);
        nearSoft = 1.0 - smoothstep(albedo.w * 1.5, albedo.w * 5.0, dist);
        radius *= 1.0 + 0.6 * nearSoft;
        alpha *= fogT * lerp(1.0, 0.55, nearSoft);
        // Never thinner than about a pixel and a half across: a smaller particle keeps that
        // footprint and fades instead, so fine grain does not sparkle/alias.
        float pxPerUnit = abs(mul(gViewProj, float4(gUp, 0.0)).y) / centre.w * 0.5 * screenInfo.y;
        float minRadius = 0.72 / max(pxPerUnit, 1e-4);
        if (radius < minRadius) {
            float q = radius / minRadius;
            if (isSand) alpha *= max(pow(q, 1.15), 0.22);
            else alpha *= q * q;
            radius = minRadius;
        }
        if (isSand) {
            // Blowing sand streaks along the wind even for fine grains.
            float windBoost = lerp(0.65, 1.25, saturate(length(vel) / 360.0));
            exposure *= lookA.y * (fine ? 0.78 : 1.05) * windBoost;
        } else {
            exposure *= lookA.y * (fine ? 0.3 : 1.0);
        }
    }
    float3 tail = -v3 * exposure;
    float len = length(tail);
    float3 axis = len > 1e-3 ? tail / len : -gUp;
    if (styled) {
        // A streak spreads the flake's light over its length: the longer, the fainter.
        len = min(len, radius * lookA.z);
        alpha *= max(sqrt(2.0 * radius / (len + 2.0 * radius)), lookB.z);
        if (alpha <= 0.002) return o;
    }
#else
    float3 v3 = float3(vel, kind == KIND_SAND ? 0.0 : -fall);
    float radius = kindA.z * lerp(0.7, 1.3, r3);
    float3 tail = -v3 * kindA.w;
    float len = length(tail);
    float3 axis = len > 1e-3 ? tail / len : -gUp;
#endif
    float3 toCam = normalize(gCamPos - p);
    float3 side = cross(axis, toCam);
    side = dot(side, side) > 1e-6 ? normalize(side) : gRight;

    static const float2 corners[6] = {float2(0, -1), float2(1, -1), float2(1, 1),
                                      float2(0, -1), float2(1, 1),  float2(0, 1)};
    float2 c = corners[vid];
    float extent = len + 2.0 * radius;
    float3 world = p - axis * radius + axis * (c.x * extent) + side * (c.y * radius);
    o.pos = mul(gViewProj, float4(world, 1.0));
    o.uv = float2(c.x * extent / radius, c.y);
    o.shape = float3(len / radius, dist, alpha);
#if LOOK >= 1
    o.fx = float2(nearSoft, styled ? 1.0 : 0.0);
#endif

    float3 sun = normalize(sunDir.xyz);
    float3 light = ambientColor.rgb + sunColor.rgb * (0.35 + 0.65 * saturate(sun.z));
    float3 col = albedo.rgb * light;
#if LOOK >= 1
    if (styled) {
        float3 veil = lookFog.rgb * light;
        if (isSand) {
            // Mineral grain colour and brightness variation: pale quartz, golden sand, darker silt.
            float3 paleQuartz = float3(1.16, 1.04, 0.84);
            float3 goldenSand = float3(0.96, 0.76, 0.48);
            float3 darkSilt   = float3(0.58, 0.44, 0.30);
            float3 grainAlb = r6 < 0.5 ? lerp(darkSilt, goldenSand, r6 * 2.0)
                                       : lerp(goldenSand, paleQuartz, (r6 - 0.5) * 2.0);
            float glint = (r6 > 0.75 ? 1.0 : 0.0) * pow(saturate(dot(-toCam, sun)), 8.0) * 0.65;
            col = grainAlb * light * lerp(0.72, 1.30, r7) + sunColor.rgb * glint;
            if (fine) col = lerp(col, veil, 0.10);
        } else {
            col *= lerp(0.84, 1.08, r4); // grain-to-grain tone
            if (fine) col = lerp(col, veil, 0.12);
        }
        col = lerp(col, veil, (1.0 - fogT) * (isSand ? 0.42 : 0.6));
    }
#endif
    if (kind == KIND_ASH && r1 > 1.0 - kindB.w) col = float3(1.6, 0.55, 0.16) * lerp(0.6, 1.2, r2);
    o.color = col;
    return o;
#endif
}


float4 PrecipPS(VSOut i) : SV_Target {
    LoadView();
#if LOOK >= 3
    float basePx = i.opt.x;
    float cocPx = i.opt.y;
    float halfStreak = i.opt.z;
    float rotZ = i.opt.w;
    float tumblePhase = i.facet.x;
    float facetCatch = i.facet.y;
    uint kind = uint(i.facet.z + 0.5);
    bool ember = kind == KIND_ASH && frac(i.facet.z + 0.5) > 0.6; // kind + 0.25 marks an ember
    float2 p = i.uv;

    float mask = 0.0;
    float facetShade = 1.0;
    float motionBlend = kind == KIND_RAIN ? 1.0
                        : kind == KIND_SAND ? smoothstep(0.30, 2.0, halfStreak)
                                            : smoothstep(0.75, 4.2, halfStreak);

    // 1. Stationary / slow-moving organic silhouette (no polygon facets) + optical DoF.
    if (motionBlend < 0.99) {
        float c = cos(rotZ), s = sin(rotZ);
        float2 rp = float2(p.x * c - p.y * s, p.x * s + p.y * c);
        float ang = dot(rp, rp) > 1e-6 ? atan2(rp.y, rp.x) : 0.0;
        if (kind == KIND_SNOW) {
            // Crisp, delicate round/crystalline snowflake: clean bright core with a smooth
            // anti-aliased edge, never a muddy blob or hollow dark-center bokeh ring.
            float crystal = 1.0 + 0.06 * cos(6.0 * ang + rotZ) + 0.04 * sin(4.0 * ang - rotZ * 1.3);
            float shapeR = max(basePx * 0.92 + cocPx * 0.45, 0.55);
            float d = length(rp) / max(shapeR * crystal, 0.25);
            float softInner = lerp(0.40, 0.05, saturate(cocPx / 4.0));
            float flake = 1.0 - smoothstep(softInner, 1.0, d);
            // Smooth filled lens disc only when real DoF blurs a foreground flake (no hollow ring).
            float orbR = max(basePx * 0.9 + cocPx * 0.85, 0.5);
            float bd = length(rp) / orbR;
            float orb = (1.0 - smoothstep(0.60, 1.0, bd)) * 0.88;
            float bokehT = smoothstep(2.2, 5.5, cocPx);
            mask = lerp(flake, orb, bokehT);
            facetShade = lerp(0.96 + 0.10 * facetCatch, 0.98, bokehT);
        } else if (kind == KIND_SAND) {
            // Delicate organic round speck of grit.
            float organic = 1.0 + 0.16 * cos(2.0 * ang + rotZ) + 0.07 * sin(5.0 * ang - rotZ);
            float d = length(rp) / max((basePx * 0.85 + cocPx * 0.5) * organic, 0.35);
            mask = exp(-2.3 * d * d);
            facetShade = 0.90 + 0.22 * facetCatch;
        } else if (ember) {
            // Tiny pinpoint hot spark: a bright core inside a soft tiny halo.
            float d = length(rp) / max(basePx * 0.80 + cocPx * 0.5, 0.75);
            float core = exp(-5.0 * d * d);
            float halo = 0.42 * exp(-1.0 * d * d);
            mask = saturate(core + halo);
            facetShade = 1.0 + 0.9 * core;
        } else {
            // Delicate irregular charcoal fleck.
            float organic = 1.0 + 0.22 * cos(2.0 * ang + rotZ) + 0.12 * sin(3.0 * ang - rotZ * 1.3);
            float shapeR = max(basePx * 0.90 + cocPx * 0.45, 0.8);
            float d = length(float2(rp.x, rp.y * 1.55)) / max(shapeR * organic, 0.3);
            mask = 1.0 - smoothstep(0.55, 1.05 + cocPx * 0.15, d);
            facetShade = 0.82 + 0.32 * facetCatch;
        }
    }

    // 2. Motion-blurred optical Gaussian shutter capsule with smooth end fade & glint modulation.
    if (motionBlend > 0.01) {
        float clampedX = clamp(p.x, -halfStreak, halfStreak);
        float2 q = float2(p.x - clampedX, p.y);
        float dist = length(q);
        float coreR, sigma;
        if (kind == KIND_RAIN) {
            // Thin crisp optical needles.
            coreR = max(0.30, basePx * 0.34);
            sigma = max(0.42, basePx * 0.28 + cocPx * 0.15);
        } else if (kind == KIND_SAND) {
            // Silky wind-whipped grit streaks.
            coreR = max(0.40, basePx * 0.42);
            sigma = max(0.55, basePx * 0.36 + cocPx * 0.30);
        } else if (kind == KIND_ASH) {
            coreR = max(0.35, basePx * 0.40 + cocPx * 0.30);
            sigma = max(0.50, basePx * 0.34 + cocPx * 0.40);
        } else {
            // Crisp snow streak without bloated Gaussian smear.
            coreR = max(0.40, basePx * 0.46 + cocPx * 0.22);
            sigma = max(0.45, basePx * 0.34 + cocPx * 0.28);
        }
        float dOut = max(dist - coreR * 0.35, 0.0);
        float streakMask = exp(-(dOut * dOut) / (2.0 * sigma * sigma));
        float alongU = p.x / max(halfStreak + coreR, 1.0);
        float shutterEnv = smoothstep(1.05, 0.24, abs(alongU));
        streakMask *= (0.35 + 0.65 * shutterEnv);
        float glintPeak;
        if (kind == KIND_RAIN) {
            // Higher-contrast glisten: a travelling specular glint plus a bright core line.
            float coreHi = exp(-(dist * dist) / (2.0 * coreR * coreR * 0.36));
            glintPeak = (0.78 + 0.62 * pow(max(0.0, cos(alongU * 2.4 + tumblePhase)), 3.0)) *
                        (1.0 + 0.45 * coreHi);
        } else if (ember) {
            glintPeak = 1.15 + 0.35 * exp(-(dist * dist) / (2.0 * coreR * coreR));
        } else {
            // Clean uniform shimmer with zero cosine dark-band striping across snow, sand, or ash.
            glintPeak = 0.95 + 0.09 * facetCatch;
        }
        mask = lerp(mask, streakMask, motionBlend);
        facetShade = lerp(facetShade, glintPeak, motionBlend);
    }

    float a = min(i.shape.z * mask, 1.0);
    float3 outCol = i.color * facetShade;
#else
    // Distance to the streak's core segment, in flake radii.
    float x = i.uv.x - 1.0;
    float along = clamp(x, 0.0, i.shape.x);
    float d = length(float2(x - along, i.uv.y));
#if LOOK >= 1
    float a;
    if (i.fx.y > 0.5) {
        // A soft head and a tail that narrows and fades to nothing. Both terms are smooth as
        // the streak shortens to a round flake.
        float narrow = lerp(1.0, 0.45, saturate(along / max(i.shape.x, 0.5)));
        float dd = length(float2(x - along, i.uv.y / narrow));
        float fade = pow(saturate(1.0 - along / (i.shape.x + 0.75)), 1.5);
        a = min(i.shape.z, 1.0) * (1.0 - smoothstep(lerp(0.3, 0.0, i.fx.x), 1.0, dd)) * fade;
    } else {
        a = i.shape.z * (1.0 - smoothstep(0.35, 1.0, d));
        a *= lerp(1.0, 0.35, saturate(along / max(i.shape.x, 1e-3)));
    }
#else
    float a = i.shape.z * (1.0 - smoothstep(0.35, 1.0, d));
    // Thin the tail so long streaks read as motion, not as rods.
    a *= lerp(1.0, 0.35, saturate(along / max(i.shape.x, 1e-3)));
#endif
    float3 outCol = i.color;
#endif

    int2 px = clamp(int2(i.pos.xy), int2(0, 0), int2(screenInfo.xy) - 1);
    uint dw, dh;
    sceneDepth.GetDimensions(dw, dh);
    int2 dq = clamp(int2((float2(px) + 0.5) * float2(dw, dh) * screenInfo.zw), int2(0, 0),
                    int2(dw, dh) - 1);
    float depth = sceneDepth.Load(int3(dq, 0));
    bool sky = cameraPos.w > 0.5 ? (depth <= 1e-6) : (depth >= 1.0 - 1e-6);
    if (!sky) {
        float2 suv = (float2(px) + 0.5) * screenInfo.zw;
        float4 w = mul(gInvViewProj, float4(suv.x * 2.0 - 1.0, 1.0 - suv.y * 2.0, depth, 1.0));
        float sceneDist = length(w.xyz / max(abs(w.w), 1e-6) * (w.w < 0.0 ? -1.0 : 1.0) - gCamPos);
        a *= saturate((sceneDist - i.shape.y) / 24.0);
    }
    if (a <= 0.002) discard;
    return float4(outCol, a);
}
