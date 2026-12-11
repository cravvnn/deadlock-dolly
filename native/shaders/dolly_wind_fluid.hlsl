// Wind fluid solver compute passes (WindFluidSolverDX11).
// Compiled at build time by tools/compile_weather_shaders.py.

#define BODIES 12
#define EMITTERS 16

struct EmitterGPU {
    float4 posRadius;        // xyz world position, w core radius (u)
    float4 dirSpeed;         // xyz normalized aim direction, w jet speed (u/s)
    float4 colorDensity;     // rgb tint, w density injection rate
    float4 coneHeightActive; // x coneCos, y heightMin, z heightMax, w activeWeight
};

cbuffer WindStep : register(b0) {
    float4 stepInfo;       // x dt (s), y sim cell size (u), z sim time (s), w swirl strength
    float4 windInfo;       // x steady windX (u/s), y steady windY (u/s), z front speed (u/s), w relax share
    float4 gridInfo;       // xy sim grid min corner (world), zw sim grid cells (w, h)
    float4 bodyInfo;       // x body count, y 1 = obstacle map bound, z carry decay, w emitter count
    float4 styleInfo;      // x gust strength, y intensity, z map origin X, w map origin Y
    float4 mapScaleInfo;   // x 1/mapSpanX, y 1/mapSpanY, z Blend fraction, w reserved
    float4 bodies[BODIES];       // xy world pos, z radius, w active
    float4 bodyVelocity[BODIES]; // xy velocity (u/s), zw unused
    EmitterGPU emitters[EMITTERS];
};

Texture2D<float4> stateIn : register(t0);
Texture2D<float> scalarIn : register(t1);
Texture2D<float> pressureIn : register(t2);
Texture2D<float> obstacleIn : register(t3); // R8_UNORM: >0.5 solid, 0..0.498 openness
Texture2D<float4> stateNext : register(t4); // Blend only: the next tick's state
RWTexture2D<float4> stateOut : register(u0);
RWTexture2D<float> scalarOut : register(u1);
SamplerState linearClamp : register(s0);

int2 Cells() { return int2(gridInfo.zw); }
bool Outside(int2 q) { return any(q < 0) || any(q >= Cells()); }
int2 Inside(int2 q) { return clamp(q, int2(0, 0), Cells() - 1); }

float2 CellWorld(int2 q) { return gridInfo.xy + (float2(q) + 0.5) * stepInfo.y; }

float SampleAirMap(int2 q) {
    float2 world = CellWorld(Inside(q));
    float2 uv = (world - styleInfo.zw) * mapScaleInfo.xy;
    if (any(uv < 0.0) || any(uv > 1.0)) return 127.0 / 255.0;
    uint mw, mh;
    obstacleIn.GetDimensions(mw, mh);
    int2 mq = clamp(int2(floor(uv * float2(mw, mh))), int2(0, 0), int2(mw - 1, mh - 1));
    return obstacleIn.Load(int3(mq, 0));
}

bool Solid(int2 q) {
    return bodyInfo.y > 0.5 && SampleAirMap(q) > 0.5;
}

float Open(int2 q) {
    if (bodyInfo.y <= 0.5) return 1.0;
    float m = SampleAirMap(q);
    return m > 0.5 ? 0.0 : saturate(m * 255.0 / 127.0);
}

float4 State(int2 q) { return stateIn.Load(int3(Inside(q), 0)); }
float2 Velocity(int2 q) { return Solid(q) ? float2(0.0, 0.0) : State(q).xy; }
float Scalar(int2 q) { return scalarIn.Load(int3(Inside(q), 0)); }

float Hash(float2 p) {
    p = frac(p * float2(0.1031, 0.1030));
    p += dot(p, p.yx + 33.33);
    return frac((p.x + p.y) * p.x);
}

float ValueNoise(float2 p) {
    float2 a = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(Hash(a), Hash(a + float2(1.0, 0.0)), f.x),
                lerp(Hash(a + float2(0.0, 1.0)), Hash(a + 1.0), f.x), f.y);
}

float2 CurlNoise(float2 p) {
    float e = 0.5, n0 = ValueNoise(p);
    return float2(ValueNoise(p + float2(0.0, e)) - n0, -(ValueNoise(p + float2(e, 0.0)) - n0)) / e;
}

float2 Hash2(float2 p) { return float2(Hash(p), Hash(p + 19.19)); }

// Voronoi cell-edge FoamLace (F2 - F1 over two scales) for torn lifted sand/snow threads.
float Lace(float2 p) {
    float2 a = floor(p), f = p - a;
    float f1 = 9.0, f2 = 9.0;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            float2 o = float2(x, y);
            float2 c = o + Hash2(a + o) * 0.85 + 0.075 - f;
            float d = dot(c, c);
            if (d < f1) { f2 = f1; f1 = d; }
            else if (d < f2) { f2 = d; }
        }
    }
    return 1.0 - smoothstep(0.02, 0.20, sqrt(f2) - sqrt(f1));
}

float FoamLace(float2 p) { return max(Lace(p), Lace(p * 2.3 + 5.1) * 0.7); }

float Lifted(float2 world) {
    float t = stepInfo.z;
    float a = FoamLace(world / 100.0);
    float b = FoamLace(world / 50.0 + t * float2(0.05, 0.10));
    // The coarse lace torn by the drifting fine lace into threads.
    float d = max(a - 0.5 * b, 0.0);
    return d * d;
}

float2 Along() {
    float s = length(windInfo.xy);
    return s > 1.0 ? windInfo.xy / s : float2(1.0, 0.0);
}

float Front(float2 world) {
    float2 d = Along();
    float2 q = float2(dot(world, d) - stepInfo.z * windInfo.z, dot(world, float2(-d.y, d.x)));
    float n = ValueNoise(q / float2(1100.0, 2800.0) + stepInfo.z * float2(0.0, 0.05)) * 0.65 +
              ValueNoise(q / float2(380.0, 900.0) + 7.3 - stepInfo.z * float2(0.0, 0.09)) * 0.35;
    return smoothstep(0.46, 0.76, n);
}

float Banks(float2 world) {
    float2 d = Along(), n = float2(-d.y, d.x);
    float2 q = float2(dot(world, d) - stepInfo.z * windInfo.z * 0.7, dot(world, n));
    float b = ValueNoise(q / float2(620.0, 380.0) + float2(0.0, stepInfo.z * 0.03)) * 0.62 +
              ValueNoise(q / float2(240.0, 150.0) + 5.3 - float2(0.0, stepInfo.z * 0.05)) * 0.38;
    return smoothstep(0.40, 0.70, b);
}

float2 Target(float2 world) {
    float baseSpeed = length(windInfo.xy);
    float surge = (140.0 + baseSpeed) * 1.7 * styleInfo.x * (0.3 + 0.7 * Front(world));
    return Along() * (baseSpeed + surge);
}

float Sheltered(int2 q) { return lerp(0.5, 1.0, Open(q)); }

float EmitterWeight(EmitterGPU e, float2 world, out float2 jetDir) {
    jetDir = float2(1.0, 0.0);
    float aw = e.coneHeightActive.w;
    if (aw <= 0.001) return 0.0;
    float r = max(e.posRadius.w, 16.0);
    float2 rel = world - e.posRadius.xy;
    float d = length(rel);
    if (d > r * 2.5) return 0.0;

    float2 dxy = e.dirSpeed.xy;
    float dlen = length(dxy);
    if (dlen > 0.01) {
        jetDir = dxy / dlen;
    } else {
        jetDir = d > 1.0 ? rel / d : float2(1.0, 0.0);
    }

    float radial = exp(-(d * d) / (r * r));
    float core = 1.0 - smoothstep(r * 0.20, r * 0.60, d);
    float coneCos = e.coneHeightActive.x;
    float cone = 1.0;
    if (coneCos > -0.95 && d > 1.0) {
        float align = dot(rel / d, jetDir);
        cone = smoothstep(coneCos - 0.18, coneCos + 0.18, align);
    }
    return max(core, radial * cone) * aw;
}

[numthreads(8, 8, 1)]
void Curl(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    scalarOut[q] = (Velocity(q + int2(1, 0)).y - Velocity(q - int2(1, 0)).y -
                    Velocity(q + int2(0, 1)).x + Velocity(q - int2(0, 1)).x) / (2.0 * stepInfo.y);
}

[numthreads(8, 8, 1)]
void Force(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    if (Solid(q)) {
        stateOut[q] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    float dt = stepInfo.x;
    float h = stepInfo.y;
    float4 s = State(q);
    float2 world = CellWorld(q);
    float2 target = Target(world) * Sheltered(q);
    float2 v = s.xy + (target - s.xy) * windInfo.w;

    // Vorticity confinement
    float2 slope = float2(abs(Scalar(q + int2(1, 0))) - abs(Scalar(q - int2(1, 0))),
                          abs(Scalar(q + int2(0, 1))) - abs(Scalar(q - int2(0, 1))));
    float steep = length(slope);
    if (steep > 1e-5) {
        v += float2(slope.y, -slope.x) / steep * Scalar(q) * h * stepInfo.w * dt;
    }

    // Multi-scale divergence-free turbulence scaled by air speed
    float spd = length(v);
    v += (CurlNoise(world * 0.0045 + stepInfo.z * float2(0.11, -0.08)) * 1.6 +
          CurlNoise(world * 0.013 + 4.7 - stepInfo.z * float2(0.19, 0.15)) +
          CurlNoise(world * 0.04 + 9.1 + stepInfo.z * float2(0.4, 0.3)) * 0.7) * spd * 0.9 * dt;
    v += CurlNoise((world - Along() * stepInfo.z * windInfo.z * 0.25) / 490.0) * spd * 1.4 * dt;

    // Ambient Voronoi FoamLace lifted sand/dust
    float front = 0.3 + 0.7 * Front(world);
    float lift = (0.35 + 0.65 * Banks(world)) * (0.55 + 0.45 * saturate(Lifted(world) * 3.0)) *
                 front * Sheltered(q) * styleInfo.y;
    float carried = s.z * bodyInfo.z + lift * 1.4 * dt;

    // 12 Hero Wakes (BODIES)
    int bCount = min(int(bodyInfo.x), BODIES);
    [loop] for (int i = 0; i < bCount; ++i) {
        if (bodies[i].w <= 0.001) continue;
        float2 away = world - bodies[i].xy;
        float r = max(bodies[i].z, h * 1.25);
        float d = length(away);
        if (d >= r * 3.0) continue;
        float share = saturate(1.0 - d / r) * bodies[i].w;
        float2 bv = bodyVelocity[i].xy;
        float bspd = length(bv);
        v = lerp(v, bv, share * share * 0.85);
        // Bow-wave push + dust kickup proportional to hero running speed
        if (d > 1.0) {
            v += (away / d) * bspd * share * 0.35 * min(dt * 12.0, 1.0);
        }
        carried += share * saturate(bspd / 280.0) * 1.8 * dt;
    }

    // 16 World-Placed Directional Emitters (EMITTERS)
    int eCount = min(int(bodyInfo.w), EMITTERS);
    [loop] for (int ei = 0; ei < eCount; ++ei) {
        float2 jetDir;
        float w = EmitterWeight(emitters[ei], world, jetDir);
        if (w <= 0.001) continue;
        float jetSpd = emitters[ei].dirSpeed.w;
        v += jetDir * jetSpd * w * min(dt * 6.0, 1.0);
        carried += emitters[ei].colorDensity.w * w * 3.2 * dt;
    }

    // Open inflow boundary at map perimeter
    if (any(q < 2) || any(q >= Cells() - 2)) {
        v = target;
    }
    stateOut[q] = float4(v, clamp(carried, 0.0, 2.4), 0.0);
}

[numthreads(8, 8, 1)]
void Advect(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    if (Solid(q)) {
        stateOut[q] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    float2 from = float2(q) + 0.5 - State(q).xy * stepInfo.x / stepInfo.y;
    float4 s = stateIn.SampleLevel(linearClamp, from / gridInfo.zw, 0);

    // Clamped 4x4 Catmull-Rom advection for carried density to preserve sharp wisps & threads
    float2 f = from - 0.5;
    int2 b = int2(floor(f));
    float2 t = f - float2(b);
    float2 w[4] = {
        t * (-0.5 + t * (1.0 - 0.5 * t)),
        1.0 + t * t * (-2.5 + 1.5 * t),
        t * (0.5 + t * (2.0 - 1.5 * t)),
        t * t * (-0.5 + 0.5 * t)
    };
    float sum = 0.0, lo = 1e9, hi = -1e9;
    [unroll] for (int y = 0; y < 4; ++y) {
        [unroll] for (int x = 0; x < 4; ++x) {
            float c = State(b + int2(x - 1, y - 1)).z;
            sum += c * w[x].x * w[y].y;
            if ((x == 1 || x == 2) && (y == 1 || y == 2)) {
                lo = min(lo, c);
                hi = max(hi, c);
            }
        }
    }
    stateOut[q] = float4(s.xy, clamp(sum, lo, hi), 0.0);
}

[numthreads(8, 8, 1)]
void Divergence(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    float open = Open(q);
    scalarOut[q] = (Velocity(q + int2(1, 0)).x - Velocity(q - int2(1, 0)).x +
                    Velocity(q + int2(0, 1)).y - Velocity(q - int2(0, 1)).y) /
                   (2.0 * stepInfo.y) * open * open;
}

float Pressure(int2 q, float here) {
    return Solid(q) ? here : pressureIn.Load(int3(Inside(q), 0));
}

[numthreads(8, 8, 1)]
void Jacobi(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    float here = pressureIn.Load(int3(q, 0));
    scalarOut[q] = (Pressure(q + int2(1, 0), here) + Pressure(q - int2(1, 0), here) +
                    Pressure(q + int2(0, 1), here) + Pressure(q - int2(0, 1), here) -
                    Scalar(q) * stepInfo.y * stepInfo.y) * 0.25;
}

[numthreads(8, 8, 1)]
void Project(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    if (Solid(q)) {
        stateOut[q] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    float4 s = State(q);
    float here = pressureIn.Load(int3(q, 0));
    float2 v = s.xy - float2(Pressure(q + int2(1, 0), here) - Pressure(q - int2(1, 0), here),
                             Pressure(q + int2(0, 1), here) - Pressure(q - int2(0, 1), here)) /
                      (2.0 * stepInfo.y);

    float2 world = CellWorld(q);
    float most = length(Target(world)) * Sheltered(q) * 1.35 + 80.0;
    int eCount = min(int(bodyInfo.w), EMITTERS);
    [loop] for (int ei = 0; ei < eCount; ++ei) {
        if (emitters[ei].coneHeightActive.w <= 0.001) continue;
        float r = max(emitters[ei].posRadius.w, 16.0);
        float d = length(world - emitters[ei].posRadius.xy);
        if (d < r * 3.0) {
            float boost = (1.0 - smoothstep(r * 0.5, r * 3.0, d)) * abs(emitters[ei].dirSpeed.w);
            most = max(most, boost * 1.25 + 120.0);
        }
    }

    float now = length(v);
    if (now > most) v *= most / now;

    // Zero-flux wall boundary condition
    if (Solid(q + int2(1, 0))) v.x = min(v.x, 0.0);
    if (Solid(q - int2(1, 0))) v.x = max(v.x, 0.0);
    if (Solid(q + int2(0, 1))) v.y = min(v.y, 0.0);
    if (Solid(q - int2(0, 1))) v.y = max(v.y, 0.0);

    stateOut[q] = float4(clamp(v, -2000.0, 2000.0), s.z, 0.0);
}

// The state rendered between two fixed ticks: an exact blend by the fraction of the
// tick elapsed (mapScaleInfo.z), so any frame rate sees smooth, reproducible motion.
[numthreads(8, 8, 1)]
void Blend(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    float4 st = lerp(stateIn.Load(int3(q, 0)), stateNext.Load(int3(q, 0)), mapScaleInfo.z);
    // Hero wakes, a pure function of this frame's hero positions: air steers around each
    // hero, goes calm behind them and stirs a little dust at their feet. Applied here
    // rather than in the ticks, so the same replay time always gives the same state.
    int bCount = min(int(bodyInfo.x), BODIES);
    if (bCount > 0) {
        float2 world = CellWorld(q);
        float2 v = st.xy;
        float ambient = length(st.xy);
        [loop] for (int i = 0; i < bCount; ++i) {
            float2 away = world - bodies[i].xy;
            float r = max(bodies[i].z, stepInfo.y * 1.25);
            float d = length(away);
            if (d >= r * 3.0 || bodies[i].w <= 0.001) continue;
            float2 n = d > 1e-3 ? away / d : float2(1.0, 0.0);
            float near = saturate(1.0 - (d - r) / (2.0 * r)) * bodies[i].w;
            // No flow into the hero: drop the inward part and send it round the sides.
            float inward = min(dot(v, n), 0.0);
            float2 side = float2(-n.y, n.x) * (dot(v, float2(-n.y, n.x)) >= 0.0 ? 1.0 : -1.0);
            v += (-n * inward + side * -inward * 0.6) * near;
            // Calm lee downwind.
            float sp = length(v);
            float lee = sp > 1e-3 ? saturate(dot(n, v / sp)) : 0.0;
            v *= 1.0 - 0.55 * lee * saturate(1.0 - d / (3.0 * r)) * bodies[i].w;
            // Still air at the hero, with dust kicked up by the wind hitting them.
            float core = saturate(1.0 - d / r) * bodies[i].w;
            v *= 1.0 - 0.8 * core;
            st.z += core * saturate(ambient / 300.0) * 0.25;
        }
        st.xy = v;
    }
    stateOut[q] = st;
}
