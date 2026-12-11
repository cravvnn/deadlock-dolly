// Lens rain: water drops and runoff streaks drawn into a water map (WaterVS / WaterPS),
// then the scene refracted through it (CompositeVS / CompositePS). One file for both
// passes; each entry point only binds the resources it reads.
// Compiled at build time by tools/compile_weather_shaders.py.

cbuffer Params : register(b0) { float4 a; float4 b; float4 c; };

// ---- Water map pass ----
struct Water { float4 ends; float4 look; }; // ends: u0 v0 u1 v1; look: R, water, kind, W
StructuredBuffer<Water> drops : register(t0);
struct V {
    float4 pos : SV_Position;
    float2 local : TEXCOORD0;   // along the segment from (u0, v0), across it
    float4 shape : TEXCOORD1;   // length, R, water, kind
    float4 frame : TEXCOORD2;   // segment direction (xy) and its perpendicular (zw)
    float extra : TEXCOORD3;    // W (running drops)
};
V WaterVS(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    const float2 corners[6] = { float2(0,-1), float2(0,1), float2(1,1),
                                float2(0,-1), float2(1,1), float2(1,-1) };
    float2 k = corners[vid];
    Water w = drops[iid];
    float aspect = a.x;
    float2 p0 = w.ends.xy, p1 = w.ends.zw;
    float2 axis = p1 - p0;
    float len = length(axis);
    float2 dir = len > 1e-6 ? axis / len : float2(1.0, 0.0);
    float2 perp = float2(-dir.y, dir.x);
    float r = w.look.x, kind = w.look.z;
    float before = kind == 1.0 ? 0.4 * r : (kind == 2.0 ? 0.4 * w.look.w : r);
    float after = kind == 1.0 ? 0.4 * r : r;
    float along = lerp(-before, len + after, k.x);
    float across = k.y * r;
    float2 p = p0 + dir * along + perp * across;
    V o;
    o.pos = float4(p.x / aspect * 2.0 - 1.0, 1.0 - 2.0 * p.y, 0.0, 1.0);
    o.local = float2(along, across);
    o.shape = float4(len, r, w.look.y, kind);
    o.frame = float4(dir, perp);
    o.extra = w.look.w;
    return o;
}
// The channel's sideways slope at x = distance from its centre line / half-width:
// a thin film inside and a meniscus at the edge (dark line, bright line inside).
float channel_slope(float x, float e, out float rim) {
    float m = saturate((x - (1.0 - e)) / e);
    float u = saturate((x - (1.0 - 2.0 * e)) / e);
    rim = m;
    return m * m * (3.0 - 2.0 * m) - 0.4 * 4.0 * u * (1.0 - u) * (1.0 - m);
}
float smooth_min(float a, float b, float k) {
    float h = saturate(0.5 + 0.5 * (b - a) / k);
    return lerp(b, a, h) - k * h * (1.0 - h);
}
// rg: slope weighted by thickness, b: thickness, a: coverage. Drops weigh 4x so they
// win the slope average where they sit on a streak.
float4 WaterPS(V i) : SV_Target {
    float len = i.shape.x, r = i.shape.y, water = i.shape.z, kind = i.shape.w;
    float along = i.local.x, across = i.local.y;
    if (kind == 1.0) {
        // Streak: water is the fraction of its life left (it dries at constant width).
        if (along < -0.4 * r || along > len + 0.4 * r) discard;
        float x = abs(across) / r;
        if (x >= 1.0) discard;
        float rim;
        float s = channel_slope(x, max(0.22, 2.0 * fwidth(x)), rim) * sqrt(water);
        float2 slope = sign(across) * s * i.frame.zw;
        float t = water * (0.15 + 0.85 * rim);           // thin film, heavy rim
        float cover = saturate((1.0 - x) / (1.5 * max(fwidth(x), 1e-4))) *
                      smoothstep(0.0, 0.25, water);
        return float4(slope * t, t, cover);
    }
    if (kind == 2.0) {
        // Running drop: head and channel as one signed-distance shape.
        float wc = i.extra;
        float2 head = float2(along - len, across);
        float head_sd = length(head) - r;
        float channel_sd = along < -0.4 * wc ? 1e3 : abs(across) - wc;
        if (along > len)
            channel_sd = length(head) - wc;
        float sd = smooth_min(head_sd, channel_sd, 0.5 * r);
        // Screen derivatives give the outward direction in picture axes (v down);
        // taken before any discard so neighbouring pixels still contribute.
        float2 grad = float2(ddx(sd), ddy(sd));
        float e = -sd;                                // depth inside the outline
        float fw = max(fwidth(e), 1e-6);
        if (sd >= 0.0) discard;
        float grad_len = length(grad);
        float2 outward = grad_len > 1e-12 ? grad / grad_len : float2(0.0, 0.0);
        // 1 at the head, fading out over about a radius up the channel.
        float near = saturate(1.0 - (length(head) - 0.6 * r) / (1.2 * r));
        float rim;
        float channel = channel_slope(1.0 - saturate(e / wc), max(0.22, 2.0 * fw / wc), rim);
        float dome = 1.0 - saturate(e / r);          // like a resting drop: steep at the rim
        float s = lerp(channel, dome, near);
        float t = lerp(0.15 + 0.85 * rim, 4.0 * sqrt(saturate(1.0 - dome * dome)), near) * water;
        float cover = saturate(e / (1.5 * fw)) * water;
        return float4(outward * s * t, t, cover);
    }
    // Resting drop: a disc.
    float2 d = float2(along - len, across) / r;
    float q = dot(d, d);
    if (q >= 1.0) discard;
    float h = sqrt(1.0 - q);                    // height of the water's rounded surface
    float t = water * h;
    float edge = saturate((1.0 - q) * 6.0);
    float2 slope = d.x * i.frame.xy + d.y * i.frame.zw;  // back to picture axes (v down)
    return float4(slope * t * 4.0, t * 4.0, water * edge);
}

// ---- Composite pass ----
// Full-screen triangle limited to the picture by the viewport.
Texture2D scene : register(t0);
Texture2D water : register(t1);
SamplerState linear_clamp : register(s0);
float4 CompositeVS(uint vid : SV_VertexID) : SV_Position {
    float2 p = float2((vid << 1) & 2, vid & 2);
    return float4(p * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
float4 CompositePS(float4 pos : SV_Position) : SV_Target {
    float refraction = a.y, softness = a.z, lod_max = a.w;
    float2 origin = b.xy, size = b.zw, scene_size = c.xy;
    int2 px = int2(pos.xy);
    float4 dry = scene.Load(int3(px, 0));
    float4 wv = water.SampleLevel(linear_clamp, (pos.xy - origin) / size, 0.0);
    float cover = saturate(wv.a);
    if (cover <= (1.0 / 512.0)) return dry;
    float thick = max(wv.b, 1e-4);
    float2 slope = wv.rg / thick;
    // A drop acts as a small lens: it shows a shrunken, flipped view of the
    // scene behind it, so the sample moves against the slope. The view stays
    // mostly sharp; softness adds a little blur where the water is thick.
    float2 offset = -slope * refraction * 0.11 * float2(size.y / scene_size.x, size.y / scene_size.y);
    float2 uv = pos.xy / scene_size + offset;
    float lod = softness * min(lod_max, 2.0) * saturate(thick * 1.2);
    float3 wet = scene.SampleLevel(linear_clamp, uv, lod).rgb;
    float edge = dot(slope, slope);
    wet *= lerp(1.0, 0.6, edge * edge * edge);        // thin dark rim at the edge
    // A small highlight from a light above and to the left of the lens.
    float3 normal = normalize(float3(slope.x, -slope.y, 0.8));
    float glint = pow(saturate(dot(normal, normalize(float3(-0.35, 0.55, 0.76)))), 48.0);
    wet += 0.35 * glint * saturate(thick * 2.0);
    // The edge facing the light catches it, so a streak shows one bright side.
    float slope_len = length(slope);
    if (slope_len > 1e-4)
        wet += 0.25 * pow(saturate(dot(slope / slope_len, normalize(float2(-0.35, -0.55)))), 4.0) *
               smoothstep(0.5, 0.9, slope_len);
    return float4(lerp(dry.rgb, wet, cover), dry.a);
}
