cbuffer Params : register(b0) { float4 a; float4 b; float4 c; };

struct Water { float4 ends; float4 look; };
StructuredBuffer<Water> drops : register(t0);
struct V {
    float4 pos : SV_Position;
    float2 local : TEXCOORD0;
    float4 shape : TEXCOORD1;
    float4 frame : TEXCOORD2;
    float extra : TEXCOORD3;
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
float4 WaterPS(V i) : SV_Target {
    float len = i.shape.x, r = i.shape.y, water = i.shape.z, kind = i.shape.w;
    float along = i.local.x, across = i.local.y;
    if (kind == 1.0) {
        if (along < -0.4 * r || along > len + 0.4 * r) discard;
        float x = abs(across) / r;
        if (x >= 1.0) discard;
        float rim;
        float s = channel_slope(x, max(0.22, 2.0 * fwidth(x)), rim) * sqrt(water);
        float2 slope = sign(across) * s * i.frame.zw;
        float t = water * (0.15 + 0.85 * rim);
        float cover = saturate((1.0 - x) / (1.5 * max(fwidth(x), 1e-4))) *
                      smoothstep(0.0, 0.25, water);
        return float4(slope * t, t, cover);
    }
    if (kind == 2.0) {
        float wc = i.extra;
        float2 head = float2(along - len, across);
        float head_sd = length(head) - r;
        float channel_sd = along < -0.4 * wc ? 1e3 : abs(across) - wc;
        if (along > len)
            channel_sd = length(head) - wc;
        float sd = smooth_min(head_sd, channel_sd, 0.5 * r);
        float2 grad = float2(ddx(sd), ddy(sd));
        float e = -sd;
        float fw = max(fwidth(e), 1e-6);
        if (sd >= 0.0) discard;
        float grad_len = length(grad);
        float2 outward = grad_len > 1e-12 ? grad / grad_len : float2(0.0, 0.0);
        float near = saturate(1.0 - (length(head) - 0.6 * r) / (1.2 * r));
        float rim;
        float channel = channel_slope(1.0 - saturate(e / wc), max(0.22, 2.0 * fw / wc), rim);
        float dome = 1.0 - saturate(e / r);
        float s = lerp(channel, dome, near);
        float t = lerp(0.15 + 0.85 * rim, 4.0 * sqrt(saturate(1.0 - dome * dome)), near) * water;
        float cover = saturate(e / (1.5 * fw)) * water;
        return float4(outward * s * t, t, cover);
    }
    float2 d = float2(along - len, across) / r;
    float q = dot(d, d);
    if (q >= 1.0) discard;
    float h = sqrt(1.0 - q);
    float t = water * h;
    float edge = saturate((1.0 - q) * 6.0);
    float2 slope = d.x * i.frame.xy + d.y * i.frame.zw;
    return float4(slope * t * 4.0, t * 4.0, water * edge);
}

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
    float2 offset = -slope * refraction * 0.11 * float2(size.y / scene_size.x, size.y / scene_size.y);
    float2 uv = pos.xy / scene_size + offset;
    float lod = softness * min(lod_max, 2.0) * saturate(thick * 1.2);
    float3 wet = scene.SampleLevel(linear_clamp, uv, lod).rgb;
    float edge = dot(slope, slope);
    wet *= lerp(1.0, 0.6, edge * edge * edge);
    float3 normal = normalize(float3(slope.x, -slope.y, 0.8));
    float glint = pow(saturate(dot(normal, normalize(float3(-0.35, 0.55, 0.76)))), 48.0);
    wet += 0.35 * glint * saturate(thick * 2.0);
    float slope_len = length(slope);
    if (slope_len > 1e-4)
        wet += 0.25 * pow(saturate(dot(slope / slope_len, normalize(float2(-0.35, -0.55)))), 4.0) *
               smoothstep(0.5, 0.9, slope_len);
    return float4(lerp(dry.rgb, wet, cover), dry.a);
}
