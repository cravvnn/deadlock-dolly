cbuffer Constants : register(b0) {
    row_major float4x4 invViewProj;
    float4 cameraPos;
    float4 screenInfo;
    float4 mode;
    float4 extraA;
    float4 extraB;
    float4 extraC;
};
Texture2D<float> sceneDepth : register(t0);
Texture2D<float4> panorama : register(t1);
TextureCube<float4> cube : register(t2);
struct ViewData {
    row_major float4x4 viewProj;
    row_major float4x4 invViewProj;
    float4 cameraPos;
    float4 right;
    float4 up;
};
StructuredBuffer<ViewData> gpuView : register(t3);
Texture2D<float> airMap : register(t4);
SamplerState wrapSampler : register(s0);
SamplerState clampSampler : register(s1);

static float4x4 gInvViewProj;
static float3 gCamPos;

bool LoadView() {
    if (mode.x > 0.5) {
        ViewData v = gpuView[0];
        gInvViewProj = v.invViewProj;
        gCamPos = v.cameraPos.xyz;
        return v.cameraPos.w > 0.5;
    }
    gInvViewProj = invViewProj;
    gCamPos = cameraPos.xyz;
    return true;
}

struct VSOut {
    float4 pos : SV_Position;
};
VSOut FullscreenVS(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

bool IsSky(float d) {
    return cameraPos.w > 0.5 ? (d <= 1e-6) : (d >= 1.0 - 1e-6);
}
float ReadDepthPx(float2 px) {
    uint dw, dh;
    sceneDepth.GetDimensions(dw, dh);
    float2 dims = max(float2(dw, dh), float2(1.0, 1.0));
    float2 halfPx = 0.5 / dims;
    float2 uv = clamp((px + 0.5) * screenInfo.zw, halfPx, 1.0 - halfPx);
    int2 q = clamp(int2(floor(uv * dims)), int2(0, 0), int2(dw, dh) - 1);
    return sceneDepth.Load(int3(q, 0));
}
float3 WorldFromPixelDepth(float2 px, float d) {
    float2 uv = (px + 0.5) * screenInfo.zw;
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 world = mul(gInvViewProj, float4(ndc, d, 1.0));
    return world.xyz / max(abs(world.w), 1e-6) * (world.w < 0.0 ? -1.0 : 1.0);
}
float3 RayDir(float2 px) {
    float farZ = cameraPos.w > 0.5 ? 1e-5 : (1.0 - 1e-5);
    return normalize(WorldFromPixelDepth(px, farZ) - gCamPos);
}

float3 Aces(float3 x) {
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}
float3 EncodeSrgb(float3 c) {
    c = saturate(c);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

static const float kPi = 3.14159265358979;

float4 SkyPS(VSOut i) : SV_Target {
    float2 px = floor(i.pos.xy);
    if (!LoadView())
        discard;
    if (!IsSky(ReadDepthPx(px)))
        discard;
    float3 d = RayDir(px);
    float s, c;
    sincos(extraA.x, s, c);
    float3 r = float3(c * d.x + s * d.y, -s * d.x + c * d.y, d.z);
    float3 color;
    if (mode.y > 1.5) {
        color = cube.SampleLevel(wrapSampler, r, 0).rgb;
    } else {
        float az = (abs(r.x) + abs(r.y) > 1e-6) ? atan2(r.y, r.x) : 0.0;
        float u = frac(0.5 - az / (2.0 * kPi) + 1.0);
        float v = acos(clamp(r.z, -1.0, 1.0)) / kPi;
        // One level: the seam at u = 0 must not pick a tiny mip.
        color = panorama.SampleLevel(wrapSampler, float2(u, v), 0).rgb;
    }
    color = max(color, 0.0) * extraA.y * extraC.rgb;
    if (mode.z > 0.5)
        color = Aces(color);
    if (mode.w > 0.5)
        color = EncodeSrgb(color);
    return float4(color, 1.0);
}

float4 FogPS(VSOut i) : SV_Target {
    float2 px = floor(i.pos.xy);
    if (!LoadView())
        discard;
    float depth = ReadDepthPx(px);
    float3 ray = RayDir(px);
    float start = extraB.x, end = extraB.y;
    bool sky = IsSky(depth);
    float3 worldPos = sky ? float3(0.0, 0.0, 0.0) : WorldFromPixelDepth(px, depth);
    float dist = sky ? start + 2.0 * (end - start) : length(worldPos - gCamPos);
    float fogged = dist - start;
    if (!(fogged > 0.0))
        discard;
    float rise = ray.z * dist;
    float x = clamp(extraB.z * rise * (fogged / max(dist, 1e-3)), -4.0, 60.0);
    float f = abs(x) < 1e-4 ? 1.0 - 0.5 * x : (1.0 - exp(-x)) / x;
    float tau = 3.0 / max(end - start, 1.0) * fogged * f;
    float amount = extraA.a * (1.0 - exp(-tau));
    if (extraB.w > 0.5 && !sky) {
        float2 uv = (worldPos.xy - extraC.xy) * extraC.zw;
        if (all(uv >= 0.0) && all(uv <= 1.0)) {
            float m = airMap.SampleLevel(clampSampler, uv, 0);
            float open = m > 0.5 ? 0.0 : saturate(m * 255.0 / 127.0);
            amount *= smoothstep(0.08, 0.55, open);
        }
    }
    if (!(amount > 0.0))
        discard;
    return float4(extraA.rgb, amount);
}
