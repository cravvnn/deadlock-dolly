#include "dolly_post_fx_dx11.hpp"
#include "dolly_dx11_device_sentinel.hpp"
#include "dolly_dx11_state_scope.hpp"
#include "dolly_odt_hlsl.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <string>

namespace post_fx {
namespace {

template <typename T> using Ptr = Microsoft::WRL::ComPtr<T>;

const char kShadersA[] = R"(
cbuffer Params : register(b0) {
    float4 g_src;     // source texel size xy, tap offset / step, 1 when the SRV is already linear
    float4 g_bright;  // prefilter threshold, knee, streak threshold (0: none), streak knee
    float4 g_view;    // output size xy, aspect, tan(hfov / 2)
    float4 g_warp;    // mode (0 off, 1 fisheye, 2 panini, 3 equisolid), strength, auto-zoom, 0
    float4 g_lut;     // on, intensity, points, 0
    float4 g_lut_min; // domain min
    float4 g_lut_inv; // 1 / (domain max - domain min)
    float4 g_hal;     // on, amount, tint, spread
    float4 g_flare;   // on, intensity, tint, dirt
    float4 g_gain;    // streak gain, dirt gain, dirt threshold lift, 0
    float4 g_grain;   // on, amount, size, frame
    float4 g_vig;     // on, amount, softness, 0
    float4 g_w2_a;    // god_rays: sun_x, sun_y, intensity, decay  | viewfinder: focus_dist, focus_band, peak_str, zebra_thresh
    float4 g_w2_b;    // god_rays: tint, has_depth, 0, 0           | viewfinder: flags (bit0 peak, bit1 zebra), color_idx, has_depth, 0
    float4 g_w2_c;    // Projection::inverse_z {a, b, c, d}
    float4 g_w2_d;    // vp_min, vp_max, reversed_z (1/0), has_projection (1/0)
    float4 g_optics_a;// moustache_on (0/1), k1, k2, auto_zoom_scale
    float4 g_optics_b;// glass_on (0/1), edge_ca, edge_softness, glass_rim
    float4 g_optics_c;// barrel_ring, hdr_input_on (0/1), odt_mode (0..3), lut_shaper (0..2)
};
Texture2D t0 : register(t0);
Texture2D t1 : register(t1);
Texture2D t2 : register(t2);
Texture2D t3 : register(t3);
Texture2D t4 : register(t4);
Texture2D t5 : register(t5);
Texture2D t6 : register(t6);
Texture3D lut3 : register(t7);
SamplerState linear_clamp : register(s0);
static const float3 LUMA = float3(0.2126, 0.7152, 0.0722);

struct VOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};
VOut vs_main(uint vid : SV_VertexID) {
    float2 p = float2((vid << 1) & 2, vid & 2);
    VOut o;
    o.pos = float4(p * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = p;
    return o;
}
float3 to_linear(float3 c) {
    c = saturate(c);
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
float3 to_display(float3 c) {
    c = max(c, 0.0);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}
float3 decode(float3 c) {
    return (g_src.w > 0.5 || g_optics_c.y > 0.5) ? odt_sanitize_linear(c) : to_linear(c);
}
float3 tap(float2 uv) {
    return t0.SampleLevel(linear_clamp, uv, 0.0).rgb;
}
float3 soft_threshold(float3 c, float threshold, float knee) {
    float peak = max(c.r, max(c.g, c.b));
    float soft = clamp(peak - threshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 1e-5);
    return c * max(soft, peak - threshold) / max(peak, 1e-4);
}

// A: 13-tap downsample of the linear scene with the soft-knee bright pass. The
// bloom prefilter thresholds the average; the flare's light-source pass
// (g_bright.z > 0) thresholds every tap first so small hot lights survive.
float3 bright_tap(float2 uv) {
    float3 c = decode(tap(uv));
    return g_bright.z > 0.0 ? soft_threshold(c, g_bright.z, g_bright.w) : c;
}
float4 ps_prefilter(VOut i) : SV_Target {
    float2 t = g_src.xy, uv = i.uv;
    float3 A = bright_tap(uv + t * float2(-2, -2)), B = bright_tap(uv + t * float2(0, -2));
    float3 C = bright_tap(uv + t * float2(2, -2)), D = bright_tap(uv + t * float2(-1, -1));
    float3 E = bright_tap(uv + t * float2(1, -1)), F = bright_tap(uv + t * float2(-2, 0));
    float3 G = bright_tap(uv), H = bright_tap(uv + t * float2(2, 0));
    float3 I = bright_tap(uv + t * float2(-1, 1)), J = bright_tap(uv + t * float2(1, 1));
    float3 K = bright_tap(uv + t * float2(-2, 2)), L = bright_tap(uv + t * float2(0, 2));
    float3 M = bright_tap(uv + t * float2(2, 2));
    float3 c = (D + E + I + J) * 0.125 + (A + B + F + G) * 0.03125 + (B + C + G + H) * 0.03125 +
               (F + G + K + L) * 0.03125 + (G + H + L + M) * 0.03125;
    return float4(g_bright.z > 0.0 ? c : soft_threshold(c, g_bright.x, g_bright.y), 1.0);
}
// B: dual-Kawase down (5 taps) and additive up (8 taps).
float4 ps_down(VOut i) : SV_Target {
    float2 h = g_src.xy * 0.5 * g_src.z;
    float3 s = tap(i.uv) * 4.0;
    s += tap(i.uv - h) + tap(i.uv + h) + tap(i.uv + float2(h.x, -h.y)) + tap(i.uv - float2(h.x, -h.y));
    return float4(s * 0.125, 1.0);
}
float4 ps_up(VOut i) : SV_Target {
    float2 h = g_src.xy * 0.5 * g_src.z;
    float3 s = tap(i.uv + float2(-2.0 * h.x, 0.0)) + tap(i.uv + float2(2.0 * h.x, 0.0)) +
               tap(i.uv + float2(0.0, -2.0 * h.y)) + tap(i.uv + float2(0.0, 2.0 * h.y));
    s += 2.0 * (tap(i.uv + float2(-h.x, h.y)) + tap(i.uv + float2(h.x, h.y)) +
                tap(i.uv + float2(h.x, -h.y)) + tap(i.uv + float2(-h.x, -h.y)));
    return float4(s / 12.0 + t1.SampleLevel(linear_clamp, i.uv, 0.0).rgb, 1.0);
}
// C: horizontal streak, a tight core and a long tail.
float4 ps_streak(VOut i) : SV_Target {
    float step = g_src.z * g_src.x;
    float3 acc = 0.0;
    float total = 0.0;
    [unroll] for (int k = -4; k <= 4; ++k) {
        float d = abs(float(k));
        float w = 0.45 * exp(-d / 0.9) + 0.55 * exp(-d / 3.0);
        acc += tap(i.uv + float2(float(k) * step, 0.0)) * w;
        total += w;
    }
    return float4(acc / total, 1.0);
}

// D1: output UV -> source UV with optional radial scale (for lateral CA).
float2 warp_uv_scaled(float2 uv, float radial_mult) {
    float mode = g_warp.x;
    float aspect = g_view.z;
    if (mode < 0.5) {
        if (g_optics_a.x > 0.5) {
            float2 p = (uv * 2.0 - 1.0) * g_optics_a.w * radial_mult;
            float inv_norm = rsqrt(aspect * aspect + 1.0);
            float2 q = p * float2(aspect, 1.0) * inv_norm;
            float r2 = dot(q, q);
            float s = max(0.25, 1.0 + g_optics_a.y * r2 + g_optics_a.z * r2 * r2);
            return (p * s) * 0.5 + 0.5;
        }
        if (abs(radial_mult - 1.0) > 1e-6) {
            float2 p = (uv * 2.0 - 1.0) * radial_mult;
            return p * 0.5 + 0.5;
        }
        return uv;
    }
    float tx = g_view.w, ty = tx / aspect;
    float2 p = (uv * 2.0 - 1.0) * radial_mult;
    float strength = g_warp.y;
    bool zoom = g_warp.z > 0.5;
    float2 s;
    if (mode < 1.5) {
        // Equidistant fisheye: the corner (auto-zoom) or the short edge pinned.
        float2 q = p * float2(tx, ty);
        float pin = zoom ? length(float2(tx, ty)) : ty;
        float r = length(q);
        float angle = min(r / pin * atan(pin), 1.45);
        float rs = lerp(r, tan(angle), strength);
        s = q * rs / max(r, 1e-6);
    } else if (mode < 2.5) {
        // Panini (cylindrical stereographic, d = strength): straight verticals.
        float d = strength;
        float2 pp;
        if (zoom) {
            float phi_max = atan(tx);
            float xmax = (d + 1.0) * sin(phi_max) / (d + cos(phi_max));
            pp = p * float2(xmax, xmax / aspect);
        } else {
            pp = p * float2(tx, ty);
        }
        float k = pp.x / (d + 1.0);
        float phi = clamp(atan(k) + asin(clamp(k * d / sqrt(1.0 + k * k), -1.0, 1.0)), -1.45, 1.45);
        float S = (d + 1.0) / (d + cos(phi));
        s = float2(tan(phi), pp.y / (S * cos(phi)));
    } else {
        // Equisolid-angle fisheye: r_eq = 2*f*sin(theta/2) preserves solid angle area.
        float2 q = p * float2(tx, ty);
        float pin = zoom ? length(float2(tx, ty)) : ty;
        float r = length(q);
        float theta_pin = atan(pin);
        float k_eq = 2.0 * sin(0.5 * theta_pin);
        float half_theta = asin(clamp((r / max(pin, 1e-6)) * 0.5 * k_eq, 0.0, 0.999));
        float angle = min(2.0 * half_theta, 1.45);
        float rs = lerp(r, tan(angle), strength);
        s = q * rs / max(r, 1e-6);
    }
    return s / float2(tx, ty) * 0.5 + 0.5;
}
float2 warp_uv(float2 uv) {
    return warp_uv_scaled(uv, 1.0);
}
uint3 pcg3d(uint3 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v;
}
// Roughly unit-variance gaussian noise per lattice point, frame and channel.
float gauss(uint2 p, uint frame, uint ch) {
    uint3 a = pcg3d(uint3(p.x, p.y, frame * 8u + ch));
    uint3 b = pcg3d(a ^ 0x9e3779b9u);
    float4 u = float4(a.xy, b.xy) * (1.0 / 4294967295.0);
    return (u.x + u.y + u.z + u.w - 2.0) * 1.7320508;
}
float value_noise(float2 x, uint frame, uint ch) {
    float2 c = floor(x), f = x - c;
    f = f * f * (3.0 - 2.0 * f);
    uint2 i = uint2(c);
    float a = gauss(i, frame, ch), b = gauss(i + uint2(1, 0), frame, ch);
    float d = gauss(i + uint2(0, 1), frame, ch), e = gauss(i + uint2(1, 1), frame, ch);
    return lerp(lerp(a, b, f.x), lerp(d, e, f.x), f.y) * 1.55;
}

float4 ps_composite(VOut i) : SV_Target {
    float2 uv = i.uv;
    float2 suv = warp_uv(uv);
    float4 raw = t0.SampleLevel(linear_clamp, suv, 0.0);
    float2 p = uv * 2.0 - 1.0;
    float aspect = g_view.z;
    float3 sampled_rgb = raw.rgb;
    float r_norm = length(p * float2(aspect, 1.0)) / length(float2(aspect, 1.0));
    if (g_optics_b.x > 0.5 && g_optics_b.y > 1e-5) {
        float ca = g_optics_b.y * 0.018 * r_norm * r_norm;
        float2 suv_r = warp_uv_scaled(uv, 1.0 + ca);
        float2 suv_b = warp_uv_scaled(uv, 1.0 - ca);
        sampled_rgb.r = t0.SampleLevel(linear_clamp, suv_r, 0.0).r;
        sampled_rgb.b = t0.SampleLevel(linear_clamp, suv_b, 0.0).b;
    }
    float3 lin = decode(sampled_rgb);
    if (g_optics_b.x > 0.5) {
        // Radial corner MTF softness (4-tap tangential + radial micro-blur).
        float soft_w = smoothstep(0.45, 1.0, r_norm) * g_optics_b.z;
        if (soft_w > 1e-4) {
            float2 dir = normalize(p + float2(1e-5, 0.0));
            float2 tang = float2(-dir.y, dir.x);
            float2 rad_step = dir * g_src.xy * (2.2 * soft_w);
            float2 tan_step = tang * g_src.xy * (3.0 * soft_w);
            float3 blur_lin = 0.25 * (
                decode(t0.SampleLevel(linear_clamp, suv + tan_step, 0.0).rgb) +
                decode(t0.SampleLevel(linear_clamp, suv - tan_step, 0.0).rgb) +
                decode(t0.SampleLevel(linear_clamp, suv + rad_step, 0.0).rgb) +
                decode(t0.SampleLevel(linear_clamp, suv - rad_step, 0.0).rgb));
            lin = lerp(lin, blur_lin, saturate(soft_w * 0.85));
        }
        // Mechanical barrel darkening near glass edge.
        if (g_optics_b.w > 1e-5) {
            float rim_mask = smoothstep(0.72, 1.04, r_norm);
            lin *= (1.0 - g_optics_b.w * 0.72 * rim_mask);
        }
        // Subtle internal glass-edge chromatic specular ring near r -> 0.93.
        if (g_optics_c.x > 1e-5) {
            float ring = exp(-pow((r_norm - 0.93) / 0.032, 2.0)) * g_optics_c.x;
            float luma = dot(lin, LUMA);
            lin += ring * 0.14 * float3(0.75, 0.88, 1.0) * (0.35 + 0.65 * saturate(luma));
        }
    }
    // 2: anamorphic flare and lens dirt (the dirt sits on the glass, unwarped).
    if (g_flare.x > 0.5) {
        float3 streak = t5.SampleLevel(linear_clamp, suv, 0.0).rgb * g_gain.x;
        float3 colour = lerp(float3(0.30, 0.66, 1.00), float3(1.00, 0.70, 0.30), g_flare.z);
        lin += (0.2 * streak + 0.8 * dot(streak, LUMA) * colour) * g_flare.y;
        if (g_flare.w > 0.0) {
            float3 bloom = max(t3.SampleLevel(linear_clamp, suv, 0.0).rgb - g_gain.z, 0.0);
            float3 wide = bloom * 0.5 * g_gain.y + 0.12 * streak;
            lin += wide * t6.SampleLevel(linear_clamp, uv, 0.0).r * g_flare.w;
        }
    }
    // 3: vignette, aspect-corrected (1 at the corner).
    if (g_vig.x > 0.5) {
        float r = length(p * float2(aspect, 1.0)) / length(float2(aspect, 1.0));
        lin *= pow(saturate(1.0 - g_vig.y * smoothstep(1.0 - g_vig.z * 0.95, 1.08, r)), 1.6);
    }
    // 4: film halation, the spread only, attenuated on highlights so nothing clips.
    if (g_hal.x > 0.5) {
        float3 a = t1.SampleLevel(linear_clamp, suv, 0.0).rgb * 0.25;
        float3 b = t2.SampleLevel(linear_clamp, suv, 0.0).rgb * (1.0 / 3.0);
        float3 c = t3.SampleLevel(linear_clamp, suv, 0.0).rgb * 0.5;
        float3 src = t4.SampleLevel(linear_clamp, suv, 0.0).rgb;
        float h = dot(0.50 * a + 0.32 * b + 0.18 * c, LUMA) - 0.55 * dot(src, LUMA);
        float3 tint = lerp(float3(1.0, 0.18, 0.06), float3(1.0, 0.45, 0.12), g_hal.z);
        lin += max(h, 0.0) * tint * g_hal.y * 4.0 * pow(1.0 - saturate(lin), 0.6);
    }
    float3 c;
    if (g_optics_c.y > 0.5) {
        if (g_optics_c.z > 2.5 && g_lut.x > 0.5) {
            float3 shaped = odt_shape_for_lut(lin, g_optics_c.w);
            float n = g_lut.z;
            float3 uvw = saturate((shaped - g_lut_min.xyz) * g_lut_inv.xyz) * ((n - 1.0) / n) + 0.5 / n;
            c = lerp(odt_deadlock(lin), lut3.SampleLevel(linear_clamp, uvw, 0.0).rgb, g_lut.y);
        } else {
            c = odt_apply(lin, g_optics_c.z);
            if (g_lut.x > 0.5) {
                float n = g_lut.z;
                float3 uvw = saturate((c - g_lut_min.xyz) * g_lut_inv.xyz) * ((n - 1.0) / n) + 0.5 / n;
                c = lerp(c, lut3.SampleLevel(linear_clamp, uvw, 0.0).rgb, g_lut.y);
            }
        }
    } else {
        c = to_display(lin);
        // 5: 3D LUT with the texel-centre correction.
        if (g_lut.x > 0.5) {
            float n = g_lut.z;
            float3 uvw = saturate((c - g_lut_min.xyz) * g_lut_inv.xyz) * ((n - 1.0) / n) + 0.5 / n;
            c = lerp(c, lut3.SampleLevel(linear_clamp, uvw, 0.0).rgb, g_lut.y);
        }
    }
    // 6: grain, last so the LUT never tints it.
    if (g_grain.x > 0.5) {
        float2 px = i.pos.xy;
        float cell = max(1.15 * g_grain.z * g_view.x / 1920.0 * 1.3, 0.5);
        uint frame = uint(g_grain.w);
        float2 g = px / cell + 64.0;
        float mono = value_noise(g, frame, 0u);
        float fine = gauss(uint2(px), frame, 1u);
        float3 chroma = float3(value_noise(g, frame, 2u), value_noise(g, frame, 3u),
                               value_noise(g, frame, 4u));
        float3 n = ((0.72 * mono + 0.28 * fine) * 0.86 + 0.14 * chroma) * 1.25;
        float l = dot(saturate(c), LUMA);
        float w = (1.0 - 0.82 * smoothstep(0.50, 0.98, l)) * (0.40 + 0.60 * smoothstep(0.0, 0.10, l));
        c += n * w * g_grain.y * 0.046;
    }
    float3 result = g_src.w > 0.5 ? to_linear(c) : saturate(c);
    return float4(result, raw.a);
}

)";

const char kShadersB[] = R"(
// Sample depth from t1 with 0.5-texel inward clamp and exact Load (never bilinearly
// blending sky and foreground across edges).
float read_depth_uv(float2 uv) {
    uint dw, dh;
    t1.GetDimensions(dw, dh);
    float2 dims = max(float2(dw, dh), float2(1.0, 1.0));
    float2 half_px = 0.5 / dims;
    float2 clamped = clamp(uv, half_px, 1.0 - half_px);
    int2 q = clamp(int2(floor(clamped * dims)), int2(0, 0), int2(dw, dh) - 1);
    return t1.Load(int3(q, 0)).r;
}

bool is_sky_depth(float d) {
    return g_w2_d.z > 0.5 ? (d <= 1e-6) : (d >= 1.0 - 1e-6);
}

// L3-16: Depth-occluded radial crepuscular god rays (48 jittered taps toward sun screen UV).
float4 ps_god_rays(VOut i) : SV_Target {
    float2 uv = i.uv;
    float4 raw = t0.SampleLevel(linear_clamp, uv, 0.0);
    float3 base_lin = decode(raw.rgb);
    float2 sun_uv = g_w2_a.xy;
    float intensity = g_w2_a.z;
    float decay = g_w2_a.w;
    bool has_depth = g_w2_b.y > 0.5;
    uint dw = 1u, dh = 1u;
    if (has_depth)
        t1.GetDimensions(dw, dh);
    float2 dims = max(float2(dw, dh), float2(1.0, 1.0));
    float2 half_px = 0.5 / dims;
    int2 max_q = max(int2(dw, dh) - 1, int2(0, 0));
    float jitter = frac(52.9829189 * frac(dot(i.pos.xy, float2(0.06711056, 0.00583715))));
    float2 delta = (sun_uv - uv) * (1.0 / 48.0) * 0.90;
    float2 cur = uv + delta * jitter;
    float illum = 1.0;
    float3 acc = 0.0;
    [loop] for (int s = 0; s < 48; ++s) {
        cur += delta;
        if (cur.x < 0.0 || cur.x > 1.0 || cur.y < 0.0 || cur.y > 1.0)
            break;
        float3 sc = decode(t0.SampleLevel(linear_clamp, cur, 0.0).rgb);
        float sky_mask = 1.0;
        if (has_depth) {
            float2 clamped = clamp(cur, half_px, 1.0 - half_px);
            int2 q = clamp(int2(floor(clamped * dims)), int2(0, 0), max_q);
            float d = t1.Load(int3(q, 0)).r;
            sky_mask = is_sky_depth(d) ? 1.0 : 0.0;
        }
        float luma = dot(sc, LUMA);
        float bright = saturate((luma - 0.18) * 1.9) * sky_mask;
        acc += sc * bright * illum;
        illum *= decay;
    }
    float3 ray_tint = lerp(float3(1.0, 0.84, 0.55), float3(0.72, 0.86, 1.0), g_w2_b.x);
    float radial_falloff = saturate(1.25 - length((uv - sun_uv) * float2(g_view.z, 1.0)));
    float3 rays = (acc / 48.0) * ray_tint * intensity * 3.0 * radial_falloff;
    float3 out_lin = base_lin + rays;
    float3 disp = to_display(out_lin);
    return float4(g_src.w > 0.5 ? to_linear(disp) : saturate(disp), raw.a);
}

// L3-04: Non-recorded live focus peaking + highlight zebra viewfinder overlay.
float4 ps_viewfinder(VOut i) : SV_Target {
    float2 uv = i.uv;
    float2 tx = g_src.xy;
    float4 raw = t0.SampleLevel(linear_clamp, uv, 0.0);
    float3 c = g_src.w > 0.5 ? to_display(max(raw.rgb, 0.0)) : saturate(raw.rgb);
    float flags = g_w2_b.x;
    bool peak_on = fmod(flags, 2.0) >= 0.5;
    bool zebra_on = flags >= 1.5;
    bool has_depth = g_w2_b.z > 0.5;

    if (peak_on) {
        // Sobel edge detector on display luma.
        float tl = dot(t0.SampleLevel(linear_clamp, uv + tx * float2(-1, -1), 0.0).rgb, LUMA);
        float tc = dot(t0.SampleLevel(linear_clamp, uv + tx * float2( 0, -1), 0.0).rgb, LUMA);
        float tr = dot(t0.SampleLevel(linear_clamp, uv + tx * float2( 1, -1), 0.0).rgb, LUMA);
        float ml = dot(t0.SampleLevel(linear_clamp, uv + tx * float2(-1,  0), 0.0).rgb, LUMA);
        float mr = dot(t0.SampleLevel(linear_clamp, uv + tx * float2( 1,  0), 0.0).rgb, LUMA);
        float bl = dot(t0.SampleLevel(linear_clamp, uv + tx * float2(-1,  1), 0.0).rgb, LUMA);
        float bc = dot(t0.SampleLevel(linear_clamp, uv + tx * float2( 0,  1), 0.0).rgb, LUMA);
        float br = dot(t0.SampleLevel(linear_clamp, uv + tx * float2( 1,  1), 0.0).rgb, LUMA);
        float gx = -tl - 2.0 * ml - bl + tr + 2.0 * mr + br;
        float gy = -tl - 2.0 * tc - tr + bl + 2.0 * bc + br;
        float edge = saturate(sqrt(gx * gx + gy * gy) * 2.6 - 0.18);

        float in_band = 1.0;
        if (has_depth) {
            if (g_w2_d.w > 0.5) {
                float d = read_depth_uv(uv);
                float vp_min = g_w2_d.x;
                float vp_max = g_w2_d.y;
                float span = max(vp_max - vp_min, 1e-6);
                float z = (d - vp_min) / span;
                float denom = g_w2_c.z * z + g_w2_c.w;
                float dist = 1e30;
                if (d >= vp_min && d <= vp_max && abs(denom) > 1e-12) {
                    float linear_dist = -(g_w2_c.x * z + g_w2_c.y) / denom;
                    if (linear_dist > 0.0)
                        dist = linear_dist;
                }
                float target = max(g_w2_a.x, 10.0);
                float half_w = max(target * g_w2_a.y, 4.0);
                in_band = 1.0 - smoothstep(half_w * 0.5, half_w * 1.4, abs(dist - target));
            } else {
                // Fail closed when depth calibration is missing.
                in_band = 0.0;
            }
        }
        float ci = g_w2_b.y;
        float3 pcol = ci < 0.5 ? float3(0.22, 0.85, 1.00)
                    : ci < 1.5 ? float3(1.00, 0.24, 0.24)
                    : ci < 2.5 ? float3(0.24, 0.95, 0.42)
                               : float3(1.00, 0.78, 0.18);
        c = lerp(c, pcol, edge * in_band * g_w2_a.z);
    }

    if (zebra_on) {
        float luma = dot(c, LUMA);
        if (luma >= g_w2_a.w) {
            float stripe = step(0.5, frac((i.pos.x + i.pos.y) / 10.0));
            c = lerp(c, stripe > 0.5 ? float3(0.06, 0.06, 0.08) : float3(1.0, 0.98, 0.94), 0.72);
        }
    }
    return float4(g_src.w > 0.5 ? to_linear(c) : saturate(c), raw.a);
}
)";

constexpr float kStreakGain = 130.0f;
constexpr float kDirtGain = 30.0f;

struct Constants {
    float src[4];
    float bright[4];
    float view[4];
    float warp[4];
    float lut[4];
    float lut_min[4];
    float lut_inv[4];
    float hal[4];
    float flare[4];
    float gain[4];
    float grain[4];
    float vig[4];
    float w2_a[4];
    float w2_b[4];
    float w2_c[4];
    float w2_d[4];
    float optics_a[4];
    float optics_b[4];
    float optics_c[4];
};
static_assert(sizeof(Constants) % 16 == 0, "Constant buffer size");

constexpr UINT kSrvSlots = dx11_state::kStateScopeSrvSlots;
using dx11_state::StateScope;

DXGI_FORMAT view_format(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return format;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

bool linear_view(DXGI_FORMAT format) {
    return format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
           format == DXGI_FORMAT_R16G16B16A16_FLOAT;
}

std::size_t texel_bytes(DXGI_FORMAT format) {
    return format == DXGI_FORMAT_R16G16B16A16_FLOAT || format == DXGI_FORMAT_R16G16B16A16_TYPELESS
               ? 8u
               : 4u;
}

bool compile(const char* entry, const char* target, Ptr<ID3DBlob>& code) {
    Ptr<ID3DBlob> errors;
    std::string src;
    src.reserve(sizeof(odt_hlsl::kOdtHelpers) + sizeof(kShadersA) + sizeof(kShadersB));
    src.append(odt_hlsl::kOdtHelpers, sizeof(odt_hlsl::kOdtHelpers) - 1);
    src.append(kShadersA, sizeof(kShadersA) - 1);
    src.append(kShadersB, sizeof(kShadersB) - 1);
    return SUCCEEDED(D3DCompile(src.data(), src.size(), "post_fx", nullptr, nullptr, entry,
                                target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors));
}

void blur(std::vector<float>& img, std::uint32_t w, std::uint32_t h, float sigma) {
    if (sigma <= 0.0f || img.empty())
        return;
    const int radius = int(std::ceil(sigma * 3.0f));
    std::vector<float> kernel(std::size_t(radius) * 2 + 1);
    float total = 0.0f;
    for (int i = -radius; i <= radius; ++i)
        total += kernel[std::size_t(i + radius)] = std::exp(-0.5f * float(i * i) / (sigma * sigma));
    for (float& k : kernel)
        k /= total;
    std::vector<float> tmp(img.size());
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int i = -radius; i <= radius; ++i) {
                const int sx = std::clamp(int(x) + i, 0, int(w) - 1);
                acc += img[std::size_t(y) * w + std::size_t(sx)] * kernel[std::size_t(i + radius)];
            }
            tmp[std::size_t(y) * w + x] = acc;
        }
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int i = -radius; i <= radius; ++i) {
                const int sy = std::clamp(int(y) + i, 0, int(h) - 1);
                acc += tmp[std::size_t(sy) * w + x] * kernel[std::size_t(i + radius)];
            }
            img[std::size_t(y) * w + x] = acc;
        }
}

}

std::shared_ptr<const LutTexels> make_lut_texels(const CubeLut& lut, std::uint64_t id) {
    if (!lut.valid())
        return nullptr;
    auto texels = std::make_shared<LutTexels>();
    texels->id = id;
    texels->size = lut.size;
    texels->rgba16f = to_rgba16f(lut);
    for (int i = 0; i < 3; ++i) {
        texels->domain_min[i] = lut.domain_min[i];
        texels->domain_max[i] = lut.domain_max[i];
    }
    return texels;
}

std::vector<std::uint8_t> generate_dirt(std::uint32_t w, std::uint32_t h, std::uint32_t seed) {
    std::vector<std::uint8_t> out;
    if (w == 0 || h == 0 || w > 8192 || h > 8192)
        return out;
    std::mt19937 rng(seed);
    auto uniform = [&](float lo, float hi) {
        return lo + (hi - lo) * float(rng() >> 8) * (1.0f / 16777216.0f);
    };
    const float scale = float(w) / 1920.0f;
    std::vector<float> discs(std::size_t(w) * h, 0.0f);
    for (int n = 0; n < 150; ++n) {
        const float band = uniform(0.0f, 1.0f);
        const float r = (band < 0.55f   ? uniform(5.0f, 14.0f)
                         : band < 0.88f ? uniform(14.0f, 34.0f)
                                        : uniform(34.0f, 70.0f)) *
                        scale;
        const float cx = uniform(0.0f, float(w)), cy = uniform(0.0f, float(h));
        const float a = uniform(0.10f, 0.55f) * (r > 30.0f * scale ? 0.55f : 1.0f);
        const bool ring = uniform(0.0f, 1.0f) < 0.45f;
        const float rim = (std::max)(1.0f, r * 0.10f);
        const int x0 = (std::max)(0, int(cx - r - 2)), x1 = (std::min)(int(w) - 1, int(cx + r + 2));
        const int y0 = (std::max)(0, int(cy - r - 2)), y1 = (std::min)(int(h) - 1, int(cy + r + 2));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const float d = std::hypot(float(x) + 0.5f - cx, float(y) + 0.5f - cy);
                float v = a * std::clamp(r - d + 0.5f, 0.0f, 1.0f);
                if (ring) {
                    const float edge = std::fabs(d - (r - rim * 0.5f));
                    v = (std::max)(v, a * 1.7f * std::clamp(rim * 0.5f + 0.5f - edge, 0.0f, 1.0f));
                }
                float& dst = discs[std::size_t(y) * w + std::size_t(x)];
                dst = (std::max)(dst, v);
            }
    }
    blur(discs, w, h, 1.6f);
    const std::uint32_t gw = w / 24 + 1, gh = h / 24 + 1;
    std::vector<float> grid(std::size_t(gw) * gh);
    for (float& g : grid)
        g = uniform(0.0f, 1.0f);
    blur(grid, gw, gh, 1.2f);
    std::vector<float> specks(std::size_t(w) * h, 0.0f);
    for (float& s : specks)
        s = uniform(0.0f, 1.0f) > 0.9985f ? 1.0f : 0.0f;
    blur(specks, w, h, 1.3f);
    out.resize(std::size_t(w) * h);
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const float gx = (float(x) + 0.5f) / float(w) * float(gw) - 0.5f;
            const float gy = (float(y) + 0.5f) / float(h) * float(gh) - 0.5f;
            const int ix = std::clamp(int(std::floor(gx)), 0, int(gw) - 1);
            const int iy = std::clamp(int(std::floor(gy)), 0, int(gh) - 1);
            const int jx = (std::min)(ix + 1, int(gw) - 1), jy = (std::min)(iy + 1, int(gh) - 1);
            const float fx = std::clamp(gx - float(ix), 0.0f, 1.0f);
            const float fy = std::clamp(gy - float(iy), 0.0f, 1.0f);
            auto at = [&](int xx, int yy) { return grid[std::size_t(yy) * gw + std::size_t(xx)]; };
            const float smear =
                (at(ix, iy) * (1 - fx) + at(jx, iy) * fx) * (1 - fy) + (at(ix, jy) * (1 - fx) + at(jx, jy) * fx) * fy;
            const std::size_t i = std::size_t(y) * w + x;
            const float v = discs[i] + smear * smear * smear * 0.55f + specks[i] * 9.0f;
            out[i] = std::uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
        }
    return out;
}

bool Renderer::fail(const char* message) {
    error_ = message;
    return false;
}

void Renderer::release() {
    *this = Renderer{};
}

void Renderer::release_resources() {
    scene_.Reset();
    scene_view_.Reset();
    desc_ = {};
    for (auto& t : down_)
        t = Target{};
    for (auto& t : up_)
        t = Target{};
    for (auto& t : streak_)
        t = Target{};
    bloom_width_ = bloom_height_ = 0;
    dirt_.Reset();
    dirt_view_.Reset();
    lut_.Reset();
    lut_view_.Reset();
    lut_id_ = 0;
    lut_size_ = 0;
    idle_frames_ = 0;
}

bool Renderer::holds_resources() const {
    return scene_ || down_[0].texture || streak_[0].texture || dirt_ || lut_;
}

std::size_t Renderer::vram_bytes() const {
    std::size_t bytes = 0;
    if (scene_)
        bytes += std::size_t(desc_.Width) * desc_.Height * texel_bytes(desc_.Format);
    auto add = [&](const Target& t) {
        if (t.texture)
            bytes += std::size_t(t.width) * t.height * 4u;
    };
    for (const auto& t : down_)
        add(t);
    for (const auto& t : up_)
        add(t);
    for (const auto& t : streak_)
        add(t);
    if (dirt_)
        bytes += std::size_t(kDirtWidth) * kDirtHeight;
    if (lut_)
        bytes += std::size_t(lut_size_) * lut_size_ * lut_size_ * 8u;
    return bytes;
}

bool Renderer::note_idle_frame() {
    if (!holds_resources()) {
        idle_frames_ = 0;
        return false;
    }
    if (++idle_frames_ < kIdleReclaimFrames)
        return false;
    release_resources();
    return true;
}

bool Renderer::ensure_shaders(ID3D11Device* device) {
    if (device_.Get() == device && composite_ps_)
        return true;
    release();
    device_ = device;
    Ptr<ID3DBlob> code;
    if (!compile("vs_main", "vs_5_0", code) ||
        FAILED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                          &vs_)))
        return fail("post-fx: vertex shader");
    struct Entry {
        const char* name;
        Ptr<ID3D11PixelShader>* shader;
    } entries[] = {{"ps_prefilter", &prefilter_ps_},
                   {"ps_down", &down_ps_},
                   {"ps_up", &up_ps_},
                   {"ps_streak", &streak_ps_},
                   {"ps_composite", &composite_ps_},
                   {"ps_god_rays", &god_rays_ps_},
                   {"ps_viewfinder", &viewfinder_ps_}};
    for (const auto& e : entries) {
        code.Reset();
        if (!compile(e.name, "ps_5_0", code) ||
            FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
                                             nullptr, &*e.shader))) {
            composite_ps_.Reset();
            return fail("post-fx: pixel shader");
        }
    }
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC depth{};
    depth.DepthEnable = FALSE;
    depth.StencilEnable = FALSE;
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(Constants);
    constants.Usage = D3D11_USAGE_DYNAMIC;
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateRasterizerState(&raster, &raster_)) ||
        FAILED(device->CreateDepthStencilState(&depth, &no_depth_)) ||
        FAILED(device->CreateSamplerState(&sampler, &linear_)) ||
        FAILED(device->CreateBuffer(&constants, nullptr, &constants_))) {
        composite_ps_.Reset();
        return fail("post-fx: pipeline state");
    }
    return true;
}

bool Renderer::ensure_scene(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& desc) {
    if (scene_ && desc_.Width == desc.Width && desc_.Height == desc.Height &&
        desc_.Format == desc.Format)
        return true;
    scene_.Reset();
    scene_view_.Reset();
    D3D11_TEXTURE2D_DESC copy{};
    copy.Width = desc.Width;
    copy.Height = desc.Height;
    copy.MipLevels = 1;
    copy.ArraySize = 1;
    copy.Format = desc.Format;
    copy.SampleDesc.Count = 1;
    copy.Usage = D3D11_USAGE_DEFAULT;
    copy.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = view_format(desc.Format);
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    if (FAILED(device->CreateTexture2D(&copy, nullptr, &scene_)) ||
        FAILED(device->CreateShaderResourceView(scene_.Get(), &view, &scene_view_))) {
        dolly::dx11::device_sentinel().check_alive(device, "post_fx_scene");
        scene_.Reset();
        scene_view_.Reset();
        return fail("post-fx: scene copy");
    }
    desc_ = desc;
    return true;
}

bool Renderer::make_target(ID3D11Device* device, Target& t, std::uint32_t width,
                           std::uint32_t height) {
    t = Target{};
    D3D11_TEXTURE2D_DESC map{};
    map.Width = (std::max)(1u, width);
    map.Height = (std::max)(1u, height);
    map.MipLevels = 1;
    map.ArraySize = 1;
    map.Format = DXGI_FORMAT_R11G11B10_FLOAT;
    map.SampleDesc.Count = 1;
    map.Usage = D3D11_USAGE_DEFAULT;
    map.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(device->CreateTexture2D(&map, nullptr, &t.texture)) ||
        FAILED(device->CreateRenderTargetView(t.texture.Get(), nullptr, &t.rtv)) ||
        FAILED(device->CreateShaderResourceView(t.texture.Get(), nullptr, &t.srv))) {
        dolly::dx11::device_sentinel().check_alive(device, "post_fx_bloom");
        t = Target{};
        return fail("post-fx: bloom target");
    }
    t.width = map.Width;
    t.height = map.Height;
    return true;
}

bool Renderer::ensure_bloom(ID3D11Device* device, std::uint32_t width, std::uint32_t height) {
    if (down_[0].texture && bloom_width_ == width && bloom_height_ == height)
        return true;
    bloom_width_ = bloom_height_ = 0;
    for (std::uint32_t level = 0; level < kBloomLevels; ++level)
        if (!make_target(device, down_[level], width >> (level + 1), height >> (level + 1)))
            return false;
    for (std::uint32_t level = 1; level + 1 < kBloomLevels; ++level)
        if (!make_target(device, up_[level - 1], width >> (level + 1), height >> (level + 1)))
            return false;
    for (auto& t : streak_)
        if (!make_target(device, t, width >> 2, height >> 2))
            return false;
    bloom_width_ = width;
    bloom_height_ = height;
    return true;
}

bool Renderer::ensure_dirt(ID3D11Device* device) {
    if (dirt_)
        return true;
    const auto texels = generate_dirt(kDirtWidth, kDirtHeight);
    if (texels.empty())
        return fail("post-fx: lens dirt");
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = kDirtWidth;
    desc.Height = kDirtHeight;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{texels.data(), kDirtWidth, 0};
    if (FAILED(device->CreateTexture2D(&desc, &data, &dirt_)) ||
        FAILED(device->CreateShaderResourceView(dirt_.Get(), nullptr, &dirt_view_))) {
        dirt_.Reset();
        dirt_view_.Reset();
        return fail("post-fx: lens dirt");
    }
    return true;
}

bool Renderer::ensure_lut(ID3D11Device* device, const std::shared_ptr<const LutTexels>& lut) {
    if (!lut || lut->size < kLutMinSize || lut->size > kLutMaxSize ||
        lut->rgba16f.size() != std::size_t(lut->size) * lut->size * lut->size * 4u)
        return false;
    if (lut_ && lut_id_ == lut->id && lut_size_ == lut->size)
        return true;
    lut_.Reset();
    lut_view_.Reset();
    D3D11_TEXTURE3D_DESC desc{};
    desc.Width = desc.Height = desc.Depth = UINT(lut->size);
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{lut->rgba16f.data(), UINT(lut->size) * 8u,
                                UINT(lut->size) * UINT(lut->size) * 8u};
    if (FAILED(device->CreateTexture3D(&desc, &data, &lut_)) ||
        FAILED(device->CreateShaderResourceView(lut_.Get(), nullptr, &lut_view_))) {
        dolly::dx11::device_sentinel().check_alive(device, "post_fx_lut");
        lut_.Reset();
        lut_view_.Reset();
        return fail("post-fx: LUT texture");
    }
    lut_id_ = lut->id;
    lut_size_ = lut->size;
    for (int i = 0; i < 3; ++i) {
        lut_domain_min_[i] = lut->domain_min[i];
        lut_domain_max_[i] = lut->domain_max[i];
    }
    return true;
}

ID3D11ShaderResourceView* Renderer::ensure_lut_srv(ID3D11Device* device,
                                                   const std::shared_ptr<const LutTexels>& lut,
                                                   std::uint32_t& out_size, float out_min[3],
                                                   float out_max[3]) {
    if (!device || !lut || !ensure_lut(device, lut) || !lut_view_ || lut_size_ < 2)
        return nullptr;
    out_size = static_cast<std::uint32_t>(lut_size_);
    for (int i = 0; i < 3; ++i) {
        out_min[i] = lut_domain_min_[i];
        out_max[i] = lut_domain_max_[i];
    }
    return lut_view_.Get();
}

bool Renderer::render(ID3D11Device* device, ID3D11DeviceContext* context,
                      ID3D11Texture2D* back_buffer, const Settings& settings,
                      const FrameInputs& frame, const std::shared_ptr<const LutTexels>& lut,
                      const OpticsSettings& optics,
                      ID3D11RenderTargetView* existing_rtv) {
    error_ = "";
    const bool hdr_in = frame.linear_hdr_srv != nullptr;
    if (!hdr_in && !settings.any_active() && !optics.any_active())
        return false;
    if (!device || !context || !back_buffer)
        return fail("post-fx: missing device or back buffer");
    if (!dolly::dx11::device_sentinel().check_alive(device, "post_fx_render"))
        return fail("post-fx: device removed");
    D3D11_TEXTURE2D_DESC desc{};
    back_buffer->GetDesc(&desc);
    const DXGI_FORMAT format = view_format(desc.Format);
    if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || format == DXGI_FORMAT_UNKNOWN ||
        !(desc.BindFlags & D3D11_BIND_RENDER_TARGET) || desc.Width < 16 || desc.Height < 16)
        return fail("post-fx: unsupported back buffer");
    idle_frames_ = 0;

    const float hfov = frame.horizontal_fov_deg;
    const bool warp = settings.warp != kWarpOff && frame.allow_warp && std::isfinite(hfov) &&
                      hfov >= 1.0f && hfov <= 170.0f;
    const bool moustache = settings.warp == kWarpOff && optics.moustache_active() && frame.allow_warp;
    const bool glass_edge = optics.glass_active();
    const bool lut_on = settings.on(kToggleLut) && settings.value(kLutIntensity) > 0.0f;
    const bool halation = settings.on(kToggleHalation) && settings.value(kHalationAmount) > 0.0f;
    const bool flare = settings.on(kToggleFlare) &&
                       (settings.value(kFlareIntensity) > 0.0f || settings.value(kDirtAmount) > 0.0f);
    const bool dirt = flare && settings.value(kDirtAmount) > 0.0f;
    const bool grain = settings.on(kToggleGrain) && settings.value(kGrainAmount) > 0.0f;
    const bool vignette = settings.on(kToggleVignette) && settings.value(kVignetteAmount) > 0.0f;
    const bool bloom = halation || flare;

    if (!ensure_shaders(device) || (!hdr_in && !ensure_scene(device, desc)) ||
        (bloom && !ensure_bloom(device, desc.Width, desc.Height)) || (dirt && !ensure_dirt(device)))
        return false;
    bool lut_ready = false;
    if (lut_on) {
        lut_ready = ensure_lut(device, lut);
        if (!lut_ready && *error_)
            return false;
    }
    if (!(hdr_in || lut_ready || halation || flare || grain || vignette || warp || moustache ||
          glass_edge))
        return false;

    Ptr<ID3D11RenderTargetView> back_target;
    if (existing_rtv) {
        D3D11_RENDER_TARGET_VIEW_DESC existing_desc{};
        existing_rtv->GetDesc(&existing_desc);
        if (existing_desc.Format == format &&
            existing_desc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D) {
            back_target = existing_rtv;
        }
    }
    if (!back_target) {
        D3D11_RENDER_TARGET_VIEW_DESC target{};
        target.Format = format;
        target.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        const HRESULT rtv_hr = device->CreateRenderTargetView(back_buffer, &target, &back_target);
        if (FAILED(rtv_hr)) {
            dolly::dx11::device_sentinel().check_result(rtv_hr, device, "post_fx_rtv");
            return fail("post-fx: back-buffer view");
        }
    }

    StateScope scope(context);
    ID3D11ShaderResourceView* src_srv = hdr_in ? frame.linear_hdr_srv : scene_view_.Get();
    const std::uint32_t src_w = hdr_in && frame.linear_hdr_w ? frame.linear_hdr_w : desc.Width;
    const std::uint32_t src_h = hdr_in && frame.linear_hdr_h ? frame.linear_hdr_h : desc.Height;
    if (!hdr_in)
        context->CopySubresourceRegion(scene_.Get(), 0, 0, 0, 0, back_buffer, 0, nullptr);

    Constants k{};
    const float width = float(desc.Width), height = float(desc.Height);
    k.src[3] = linear_view(format) ? 1.0f : 0.0f;
    k.optics_c[1] = hdr_in ? 1.0f : 0.0f;
    k.optics_c[2] = float((std::min)(frame.odt_mode, odt_hlsl::kOdtMax));
    k.optics_c[3] = float((std::min)(frame.lut_shaper, odt_hlsl::kShaperMax));
    k.view[0] = width;
    k.view[1] = height;
    k.view[2] = width / height;
    k.view[3] = std::tan(hfov * 0.5f * 3.14159265358979f / 180.0f);
    if (warp) {
        k.warp[0] = float(settings.warp);
        k.warp[1] = settings.value(kWarpStrength);
        k.warp[2] = settings.on(kToggleWarpAutoZoom) ? 1.0f : 0.0f;
    }
    if (moustache) {
        k.optics_a[0] = 1.0f;
        k.optics_a[1] = optics.k1;
        k.optics_a[2] = optics.k2;
        k.optics_a[3] = compute_moustache_auto_zoom(optics.k1, optics.k2, width / height,
                                                    settings.on(kToggleWarpAutoZoom));
    }
    if (glass_edge) {
        k.optics_b[0] = 1.0f;
        k.optics_b[1] = optics.edge_ca;
        k.optics_b[2] = optics.edge_softness;
        k.optics_b[3] = optics.glass_rim;
        k.optics_c[0] = optics.barrel_ring;
    }
    if (lut_ready) {
        k.lut[0] = 1.0f;
        k.lut[1] = settings.value(kLutIntensity);
        k.lut[2] = float(lut_size_);
        for (int i = 0; i < 3; ++i) {
            k.lut_min[i] = lut_domain_min_[i];
            k.lut_inv[i] = 1.0f / (lut_domain_max_[i] - lut_domain_min_[i]);
        }
    }
    if (halation) {
        k.hal[0] = 1.0f;
        k.hal[1] = settings.value(kHalationAmount);
        k.hal[2] = settings.value(kHalationTint);
        k.hal[3] = settings.value(kHalationSpread);
    }
    if (flare) {
        k.flare[0] = 1.0f;
        k.flare[1] = settings.value(kFlareIntensity);
        k.flare[2] = settings.value(kFlareTint);
        k.flare[3] = dirt ? settings.value(kDirtAmount) : 0.0f;
        k.gain[0] = kStreakGain;
        k.gain[1] = kDirtGain;
    }
    if (grain) {
        k.grain[0] = 1.0f;
        k.grain[1] = settings.value(kGrainAmount);
        k.grain[2] = settings.value(kGrainSize);
        k.grain[3] = float(frame.grain_frame % 65536u);
    }
    if (vignette) {
        k.vig[0] = 1.0f;
        k.vig[1] = settings.value(kVignetteAmount);
        k.vig[2] = settings.value(kVignetteSoftness);
    }

    ID3D11Buffer* constants = constants_.Get();
    auto upload = [&]() {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT map_hr = context->Map(constants, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(map_hr)) {
            dolly::dx11::device_sentinel().check_result(map_hr, device, "post_fx_cb");
            return false;
        }
        std::memcpy(mapped.pData, &k, sizeof(k));
        context->Unmap(constants, 0);
        return true;
    };
    ID3D11ShaderResourceView* no_views[kSrvSlots] = {};
    ID3D11Buffer* no_buffer = nullptr;
    UINT zero = 0;
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetVertexBuffers(0, 1, &no_buffer, &zero, &zero);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->RSSetState(raster_.Get());
    context->RSSetScissorRects(0, nullptr);
    context->OMSetDepthStencilState(no_depth_.Get(), 0);
    context->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, &constants);
    context->PSSetConstantBuffers(0, 1, &constants);
    ID3D11SamplerState* sampler = linear_.Get();
    context->PSSetSamplers(0, 1, &sampler);

    auto pass = [&](ID3D11PixelShader* shader, ID3D11RenderTargetView* out, std::uint32_t ow,
                    std::uint32_t oh, ID3D11ShaderResourceView* in, ID3D11ShaderResourceView* extra) {
        if (!upload())
            return false;
        context->PSSetShaderResources(0, kSrvSlots, no_views);
        context->OMSetRenderTargets(1, &out, nullptr);
        const D3D11_VIEWPORT viewport{0.0f, 0.0f, float(ow), float(oh), 0.0f, 1.0f};
        context->RSSetViewports(1, &viewport);
        ID3D11ShaderResourceView* views[2] = {in, extra};
        context->PSSetShaderResources(0, 2, views);
        context->PSSetShader(shader, nullptr, 0);
        context->Draw(3, 0);
        return true;
    };
    auto texel = [&](std::uint32_t w, std::uint32_t h) {
        k.src[0] = 1.0f / float((std::max)(1u, w));
        k.src[1] = 1.0f / float((std::max)(1u, h));
    };

    bool ok = true;
    if (bloom) {
        float threshold = 1.0f;
        if (halation)
            threshold = settings.value(kHalationThreshold);
        if (flare)
            threshold = (std::min)(threshold, settings.value(kFlareThreshold) - 0.1f);
        k.bright[0] = threshold;
        k.bright[1] = 0.12f;
        k.gain[2] = flare ? (std::max)(0.0f, settings.value(kFlareThreshold) - 0.1f - threshold)
                          : 0.0f;
        texel(src_w, src_h);
        k.src[2] = 1.0f;
        ok = ok && pass(prefilter_ps_.Get(), down_[0].rtv.Get(), down_[0].width, down_[0].height,
                        src_srv, nullptr);
        const float spread = halation ? settings.value(kHalationSpread) : 1.0f;
        for (std::uint32_t level = 1; ok && level < kBloomLevels; ++level) {
            texel(down_[level - 1].width, down_[level - 1].height);
            k.src[2] = spread;
            ok = pass(down_ps_.Get(), down_[level].rtv.Get(), down_[level].width,
                      down_[level].height, down_[level - 1].srv.Get(), nullptr);
        }
        for (int level = int(kBloomLevels) - 2; ok && level >= 1; --level) {
            const Target& lower = level == int(kBloomLevels) - 2 ? down_[level + 1] : up_[level];
            texel(lower.width, lower.height);
            k.src[2] = spread;
            ok = pass(up_ps_.Get(), up_[level - 1].rtv.Get(), up_[level - 1].width,
                      up_[level - 1].height, lower.srv.Get(), down_[level].srv.Get());
        }
        if (ok && flare) {
            const float base = 1.5f * settings.value(kFlareLength) * width / 1920.0f;
            k.src[0] = 2.0f / width;
            k.src[1] = 2.0f / height;
            k.src[2] = 1.0f;
            k.bright[2] = settings.value(kFlareThreshold);
            k.bright[3] = 0.04f;
            ok = pass(prefilter_ps_.Get(), streak_[1].rtv.Get(), streak_[1].width,
                      streak_[1].height, src_srv, nullptr);
            k.bright[2] = 0.0f;
            texel(streak_[0].width, streak_[0].height);
            k.src[2] = base;
            ok = ok && pass(streak_ps_.Get(), streak_[0].rtv.Get(), streak_[0].width,
                            streak_[0].height, streak_[1].srv.Get(), nullptr);
            k.src[2] = base * 5.0f;
            ok = ok && pass(streak_ps_.Get(), streak_[1].rtv.Get(), streak_[1].width,
                            streak_[1].height, streak_[0].srv.Get(), nullptr);
            k.src[2] = base * 25.0f;
            ok = ok && pass(streak_ps_.Get(), streak_[0].rtv.Get(), streak_[0].width,
                            streak_[0].height, streak_[1].srv.Get(), nullptr);
            k.bright[2] = 0.0f;
        }
    }

    if (ok) {
        k.src[0] = 1.0f / width;
        k.src[1] = 1.0f / height;
        k.src[2] = 1.0f;
        ok = upload();
    }
    if (ok) {
        context->PSSetShaderResources(0, kSrvSlots, no_views);
        ID3D11RenderTargetView* back = back_target.Get();
        context->OMSetRenderTargets(1, &back, nullptr);
        const D3D11_VIEWPORT viewport{0.0f, 0.0f, width, height, 0.0f, 1.0f};
        context->RSSetViewports(1, &viewport);
        ID3D11ShaderResourceView* views[kSrvSlots] = {
            src_srv,
            bloom ? up_[0].srv.Get() : nullptr,
            bloom ? up_[1].srv.Get() : nullptr,
            bloom ? up_[2].srv.Get() : nullptr,
            bloom ? down_[0].srv.Get() : nullptr,
            flare ? streak_[0].srv.Get() : nullptr,
            dirt ? dirt_view_.Get() : nullptr,
            lut_ready ? lut_view_.Get() : nullptr};
        context->PSSetShaderResources(0, kSrvSlots, views);
        context->PSSetShader(composite_ps_.Get(), nullptr, 0);
        context->Draw(3, 0);
    }
    context->PSSetShaderResources(0, kSrvSlots, no_views);
    return ok ? true : fail("post-fx: map constants");
}

bool Renderer::render_god_rays(ID3D11Device* device, ID3D11DeviceContext* context,
                               ID3D11Texture2D* back_buffer,
                               ID3D11ShaderResourceView* depth_srv,
                               const wave2::PostFxExt& ext, const DepthParams& depth,
                               ID3D11RenderTargetView* existing_rtv) {
    error_ = "";
    if (!ext.god_rays())
        return false;
    if (!device || !context || !back_buffer)
        return fail("god-rays: missing device or back buffer");
    if (!dolly::dx11::device_sentinel().check_alive(device, "post_fx_god_rays"))
        return fail("god-rays: device removed");
    D3D11_TEXTURE2D_DESC desc{};
    back_buffer->GetDesc(&desc);
    const DXGI_FORMAT format = view_format(desc.Format);
    if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || format == DXGI_FORMAT_UNKNOWN ||
        !(desc.BindFlags & D3D11_BIND_RENDER_TARGET) || desc.Width < 16 || desc.Height < 16)
        return fail("god-rays: unsupported back buffer");
    if (!ensure_shaders(device) || !ensure_scene(device, desc))
        return false;
    Ptr<ID3D11RenderTargetView> back_target;
    if (existing_rtv) {
        D3D11_RENDER_TARGET_VIEW_DESC existing_desc{};
        existing_rtv->GetDesc(&existing_desc);
        if (existing_desc.Format == format &&
            existing_desc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D) {
            back_target = existing_rtv;
        }
    }
    if (!back_target) {
        D3D11_RENDER_TARGET_VIEW_DESC rt{};
        rt.Format = format;
        rt.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(device->CreateRenderTargetView(back_buffer, &rt, &back_target)))
            return fail("god-rays: back buffer RTV");
    }

    StateScope saved(context);
    context->CopyResource(scene_.Get(), back_buffer);

    Constants k{};
    const float w = float(desc.Width), h = float(desc.Height);
    k.src[0] = 1.0f / w;
    k.src[1] = 1.0f / h;
    k.src[2] = 1.0f;
    k.src[3] = linear_view(format) ? 1.0f : 0.0f;
    k.view[0] = w;
    k.view[1] = h;
    k.view[2] = w / h;
    k.w2_a[0] = ext.god_rays_sun_x;
    k.w2_a[1] = ext.god_rays_sun_y;
    k.w2_a[2] = ext.god_rays_intensity;
    k.w2_a[3] = ext.god_rays_decay;
    k.w2_b[0] = ext.god_rays_tint;
    k.w2_b[1] = depth_srv ? 1.0f : 0.0f;
    k.w2_d[2] = depth.reversed_z ? 1.0f : 0.0f;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT gr_map_hr = context->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(gr_map_hr)) {
        dolly::dx11::device_sentinel().check_result(gr_map_hr, device, "post_fx_god_rays_cb");
        return fail("god-rays: map constants");
    }
    std::memcpy(mapped.pData, &k, sizeof(k));
    context->Unmap(constants_.Get(), 0);

    ID3D11ShaderResourceView* no_views[kSrvSlots]{};
    ID3D11Buffer* no_buffer = nullptr;
    UINT zero = 0;
    context->PSSetShaderResources(0, kSrvSlots, no_views);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetVertexBuffers(0, 1, &no_buffer, &zero, &zero);
    context->RSSetState(raster_.Get());
    context->RSSetScissorRects(0, nullptr);
    context->OMSetDepthStencilState(no_depth_.Get(), 0);
    context->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer* cbuf = constants_.Get();
    context->VSSetConstantBuffers(0, 1, &cbuf);
    context->PSSetConstantBuffers(0, 1, &cbuf);
    ID3D11SamplerState* smp = linear_.Get();
    context->PSSetSamplers(0, 1, &smp);
    ID3D11RenderTargetView* back = back_target.Get();
    context->OMSetRenderTargets(1, &back, nullptr);
    const D3D11_VIEWPORT vp{0.0f, 0.0f, w, h, 0.0f, 1.0f};
    context->RSSetViewports(1, &vp);
    ID3D11ShaderResourceView* srvs[2]{scene_view_.Get(), depth_srv};
    context->PSSetShaderResources(0, 2, srvs);
    context->PSSetShader(god_rays_ps_.Get(), nullptr, 0);
    context->Draw(3, 0);
    context->PSSetShaderResources(0, kSrvSlots, no_views);
    return true;
}

bool Renderer::render_viewfinder(ID3D11Device* device, ID3D11DeviceContext* context,
                                 ID3D11Texture2D* back_buffer,
                                 ID3D11ShaderResourceView* depth_srv,
                                 const wave2::PostFxExt& ext, const DepthParams& depth,
                                 ID3D11RenderTargetView* existing_rtv) {
    error_ = "";
    if (!ext.viewfinder_active())
        return false;
    if (!device || !context || !back_buffer)
        return fail("viewfinder: missing device or back buffer");
    if (!dolly::dx11::device_sentinel().check_alive(device, "post_fx_viewfinder"))
        return fail("viewfinder: device removed");
    D3D11_TEXTURE2D_DESC desc{};
    back_buffer->GetDesc(&desc);
    const DXGI_FORMAT format = view_format(desc.Format);
    if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || format == DXGI_FORMAT_UNKNOWN ||
        !(desc.BindFlags & D3D11_BIND_RENDER_TARGET) || desc.Width < 16 || desc.Height < 16)
        return fail("viewfinder: unsupported back buffer");
    if (!ensure_shaders(device) || !ensure_scene(device, desc))
        return false;
    Ptr<ID3D11RenderTargetView> back_target;
    if (existing_rtv) {
        D3D11_RENDER_TARGET_VIEW_DESC existing_desc{};
        existing_rtv->GetDesc(&existing_desc);
        if (existing_desc.Format == format &&
            existing_desc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D) {
            back_target = existing_rtv;
        }
    }
    if (!back_target) {
        D3D11_RENDER_TARGET_VIEW_DESC rt{};
        rt.Format = format;
        rt.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(device->CreateRenderTargetView(back_buffer, &rt, &back_target)))
            return fail("viewfinder: back buffer RTV");
    }

    StateScope saved(context);
    context->CopyResource(scene_.Get(), back_buffer);

    Constants k{};
    const float w = float(desc.Width), h = float(desc.Height);
    k.src[0] = 1.0f / w;
    k.src[1] = 1.0f / h;
    k.src[2] = 1.0f;
    k.src[3] = linear_view(format) ? 1.0f : 0.0f;
    k.view[0] = w;
    k.view[1] = h;
    k.view[2] = w / h;
    k.w2_a[0] = ext.focus_distance;
    k.w2_a[1] = ext.focus_band;
    k.w2_a[2] = ext.peaking_strength;
    k.w2_a[3] = ext.zebra_threshold;
    k.w2_b[0] = float((ext.peaking() ? 1 : 0) + (ext.zebras() ? 2 : 0));
    k.w2_b[1] = float(ext.peaking_color);
    k.w2_b[2] = depth_srv ? 1.0f : 0.0f;
    k.w2_b[3] = 0.0f;
    for (int i = 0; i < 4; ++i)
        k.w2_c[i] = depth.inv_z[i];
    k.w2_d[0] = depth.vp_min;
    k.w2_d[1] = depth.vp_max;
    k.w2_d[2] = depth.reversed_z ? 1.0f : 0.0f;
    k.w2_d[3] = depth.has_projection ? 1.0f : 0.0f;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT vf_map_hr = context->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(vf_map_hr)) {
        dolly::dx11::device_sentinel().check_result(vf_map_hr, device, "post_fx_viewfinder_cb");
        return fail("viewfinder: map constants");
    }
    std::memcpy(mapped.pData, &k, sizeof(k));
    context->Unmap(constants_.Get(), 0);

    ID3D11ShaderResourceView* no_views[kSrvSlots]{};
    ID3D11Buffer* no_buffer = nullptr;
    UINT zero = 0;
    context->PSSetShaderResources(0, kSrvSlots, no_views);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetVertexBuffers(0, 1, &no_buffer, &zero, &zero);
    context->RSSetState(raster_.Get());
    context->RSSetScissorRects(0, nullptr);
    context->OMSetDepthStencilState(no_depth_.Get(), 0);
    context->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer* cbuf = constants_.Get();
    context->VSSetConstantBuffers(0, 1, &cbuf);
    context->PSSetConstantBuffers(0, 1, &cbuf);
    ID3D11SamplerState* smp = linear_.Get();
    context->PSSetSamplers(0, 1, &smp);
    ID3D11RenderTargetView* back = back_target.Get();
    context->OMSetRenderTargets(1, &back, nullptr);
    const D3D11_VIEWPORT vp{0.0f, 0.0f, w, h, 0.0f, 1.0f};
    context->RSSetViewports(1, &vp);
    ID3D11ShaderResourceView* srvs[2]{scene_view_.Get(), depth_srv};
    context->PSSetShaderResources(0, 2, srvs);
    context->PSSetShader(viewfinder_ps_.Get(), nullptr, 0);
    context->Draw(3, 0);
    context->PSSetShaderResources(0, kSrvSlots, no_views);
    return true;
}

}
