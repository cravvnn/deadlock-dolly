#include "dolly_optical_dof_dx11.hpp"

#include "dolly_dx11_device_sentinel.hpp"
#include "dolly_dx11_state_scope.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#pragma comment(lib, "d3dcompiler.lib")

namespace optical_dof_dx11 {
namespace {

using Microsoft::WRL::ComPtr;
using dx11_state::StateScope;

// Split HLSL into small raw string literals (< 8 KB each) for MSVC C2026 safety.
constexpr char kShaderHeader[] = R"HLSL(
cbuffer DofParams : register(b0) {
    float4 g_size;    // width, height, 1/width, 1/height
    float4 g_tile;    // tile_w, tile_h, 1/tile_w, 1/tile_h
    float4 g_lens;    // fstop, focal_mm, focus_in, sensor_mm
    float4 g_shape;   // max_coc_px, blades, blade_rot_rad, anamorphic_squeeze
    float4 g_bokeh;   // catseye_strength, highlight_boost, bokeh_threshold, pull_push_strength
    float4 g_bias;    // near_bias, far_bias, taps_bg, taps_fg
    float4 g_inv_z;   // Projection::inverse_z {a, b, c, d}
    float4 g_depth;   // vp_min, vp_max, reversed_z (1/0), has_projection (1/0)
    float4 g_pass;    // src_inv_w, src_inv_h, flags_bitmask, 0
};

Texture2D t0 : register(t0);
Texture2D t1 : register(t1);
Texture2D t2 : register(t2);
Texture2D t3 : register(t3);
SamplerState s_pt : register(s0);
SamplerState s_lin : register(s1);

struct VsOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VsOut vs_full(uint id : SV_VertexID) {
    VsOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float3 sanitize_hdr(float3 c) {
    bool3 bad = isnan(c) || isinf(c);
    c = bad ? float3(0.0, 0.0, 0.0) : c;
    return clamp(c, float3(0.0, 0.0, 0.0), float3(65000.0, 65000.0, 65000.0));
}

float linearize_depth(float raw_d) {
    if (isnan(raw_d) || isinf(raw_d))
        return 1e6;
    if (g_depth.w > 0.5) {
        float vp_min = g_depth.x;
        float vp_max = g_depth.y;
        float span = max(vp_max - vp_min, 1e-6);
        float z = (raw_d - vp_min) / span;
        if ((g_depth.z > 0.5 && z <= 1e-6) || (g_depth.z <= 0.5 && z >= 1.0 - 1e-6))
            return 1e6;
        float denom = g_inv_z.z * z + g_inv_z.w;
        if (raw_d >= vp_min && raw_d <= vp_max && abs(denom) > 1e-12) {
            float dist = -(g_inv_z.x * z + g_inv_z.y) / denom;
            if (!isnan(dist) && !isinf(dist) && dist > 0.0)
                return min(dist, 1e6);
        }
        return 1e6;
    }
    float rz = (g_depth.z > 0.5) ? raw_d : (1.0 - raw_d);
    if (rz <= 1e-6)
        return 1e6;
    return min(7.0 / rz, 1e6);
}

float poly_radius(float theta, float blades, float rot_rad) {
    if (blades < 4.5)
        return 1.0;
    float sector = 6.28318530718 / blades;
    float a = fmod(theta + rot_rad + 62.8318530718, sector) - 0.5 * sector;
    return cos(0.5 * sector) / max(cos(a), 0.15);
}

bool catseye_clipped(float2 ap, float2 uv) {
    if (g_bokeh.x <= 0.001)
        return false;
    float2 ndc = (uv - 0.5) * 2.0;
    float2 shift = ndc * (g_bokeh.x * 0.72);
    return dot(ap - shift, ap - shift) > 1.0;
}

float3 apply_highlight_boost(float3 c) {
    float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    if (lum > g_bokeh.z && g_bokeh.y > 0.001) {
        float excess = min((lum - g_bokeh.z) / max(lum, 1e-4), 1.0);
        return c * (1.0 + g_bokeh.y * excess);
    }
    return c;
}

// Jimenez (2014) Interleaved Gradient Noise for per-pixel Vogel spiral rotation.
float ign_noise(float2 p) {
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}
)HLSL";

constexpr char kShaderStages123[] = R"HLSL(
// Stage 1: Full-res signed physical thin-lens CoC (pixels).
// Negative = foreground (closer than focus), positive = background (farther).
float ps_coc(VsOut i) : SV_Target {
    float raw_d = t0.SampleLevel(s_pt, i.uv, 0).r;
    float d_in = linearize_depth(raw_d);
    float f_in = g_lens.y / 25.4;
    float sensor_in = max(g_lens.w / 25.4, 0.1);
    float focus_in = max(g_lens.z, f_in + 1.0);
    float aperture_in = f_in / max(g_lens.x, 0.5);
    float coc_sensor = aperture_in * f_in * (d_in - focus_in) /
                       (max(d_in, 1.0) * max(focus_in - f_in, 1.0));
    float coc_px = (coc_sensor / sensor_in) * g_size.x;
    coc_px *= (coc_px < 0.0) ? g_bias.x : g_bias.y;
    if (isnan(coc_px) || isinf(coc_px))
        coc_px = 0.0;
    return clamp(coc_px, -g_shape.x, g_shape.x);
}

// Stage 2A: 1/16 resolution tile min_coc and max_abs_coc.
float2 ps_tile_minmax(VsOut i) : SV_Target {
    int2 base = int2(floor(i.pos.xy)) * 16;
    int2 max_coord = int2(int(g_size.x) - 1, int(g_size.y) - 1);
    float min_coc = g_shape.x;
    float max_abs = 0.0;
    [loop] for (int y = 0; y < 16; ++y) {
        int py = min(base.y + y, max_coord.y);
        [loop] for (int x = 0; x < 16; ++x) {
            int px = min(base.x + x, max_coord.x);
            float c = t0.Load(int3(px, py, 0)).r;
            min_coc = min(min_coc, c);
            max_abs = max(max_abs, abs(c));
        }
    }
    return float2(min_coc, max_abs);
}

// Stage 2B: 5x5 tile neighborhood dilation so large FG bokeh bleeds across tiles.
float2 ps_tile_dilate(VsOut i) : SV_Target {
    int2 tc = int2(floor(i.pos.xy));
    int2 max_tc = int2(int(g_tile.x) - 1, int(g_tile.y) - 1);
    float min_coc = g_shape.x;
    float max_abs = 0.0;
    [unroll] for (int dy = -2; dy <= 2; ++dy) {
        [unroll] for (int dx = -2; dx <= 2; ++dx) {
            int2 p = clamp(tc + int2(dx, dy), int2(0, 0), max_tc);
            float2 v = t0.Load(int3(p, 0)).rg;
            min_coc = min(min_coc, v.x);
            max_abs = max(max_abs, v.y);
        }
    }
    return float2(min_coc, max_abs);
}

// Stage 2C: Half-res CoC-masked premultiplied HDR prefilter for BG & FG mip pyramids.
// Energy-conserving average across 2x2 full-res texels: out.rgb = sum(rgb*w)*0.25,
// out.a = sum(w)*0.25, so mip filtering never leaks foreground into BG bokeh (or vice versa)
// and sub-pixel HDR lights integrate smoothly instead of stamping Vogel-spiral dot clusters.
float4 ps_prefilter_bg(VsOut i) : SV_Target {
    int2 base = int2(floor(i.pos.xy)) * 2;
    int2 max_p = int2(int(g_size.x) - 1, int(g_size.y) - 1);
    float3 sum_rgb = float3(0.0, 0.0, 0.0);
    float sum_w = 0.0;
    [unroll] for (int dy = 0; dy < 2; ++dy) {
        [unroll] for (int dx = 0; dx < 2; ++dx) {
            int2 p = min(base + int2(dx, dy), max_p);
            float c = t1.Load(int3(p, 0)).r;
            float w = smoothstep(0.0, 0.75, c);
            if (w > 1e-4) {
                float3 col = sanitize_hdr(apply_highlight_boost(sanitize_hdr(t0.Load(int3(p, 0)).rgb)));
                sum_rgb += col * w;
                sum_w += w;
            }
        }
    }
    return float4(sum_rgb * 0.25, sum_w * 0.25);
}

float4 ps_prefilter_fg(VsOut i) : SV_Target {
    int2 base = int2(floor(i.pos.xy)) * 2;
    int2 max_p = int2(int(g_size.x) - 1, int(g_size.y) - 1);
    float3 sum_rgb = float3(0.0, 0.0, 0.0);
    float sum_w = 0.0;
    [unroll] for (int dy = 0; dy < 2; ++dy) {
        [unroll] for (int dx = 0; dx < 2; ++dx) {
            int2 p = min(base + int2(dx, dy), max_p);
            float c = t1.Load(int3(p, 0)).r;
            float w = smoothstep(0.0, 0.75, -c);
            if (w > 1e-4) {
                float3 col = sanitize_hdr(apply_highlight_boost(sanitize_hdr(t0.Load(int3(p, 0)).rgb)));
                sum_rgb += col * w;
                sum_w += w;
            }
        }
    }
    return float4(sum_rgb * 0.25, sum_w * 0.25);
}

// Energy-preserving 2x2 premultiplied downsample for HDR mip chain (mip[l-1] -> mip[l]).
float4 ps_mip_down(VsOut i) : SV_Target {
    float2 o = g_pass.xy * 0.5;
    float4 c0 = t0.SampleLevel(s_lin, clamp(i.uv + float2(-o.x, -o.y), 0.0, 1.0), 0);
    float4 c1 = t0.SampleLevel(s_lin, clamp(i.uv + float2( o.x, -o.y), 0.0, 1.0), 0);
    float4 c2 = t0.SampleLevel(s_lin, clamp(i.uv + float2(-o.x,  o.y), 0.0, 1.0), 0);
    float4 c3 = t0.SampleLevel(s_lin, clamp(i.uv + float2( o.x,  o.y), 0.0, 1.0), 0);
    return (c0 + c1 + c2 + c3) * 0.25;
}

// Stage 3A: Background gather with per-pixel IGN rotation and tap-spacing mip LOD selection.
// t0 = full-res hdr_src, t1 = coc, t2 = half-res CoC-masked bg_mip chain.
float4 ps_bg_gather(VsOut i) : SV_Target {
    float coc_c = t1.SampleLevel(s_pt, i.uv, 0).r;
    if (coc_c < -0.25)
        return float4(0.0, 0.0, 0.0, 0.0);
    float3 sharp = sanitize_hdr(t0.SampleLevel(s_pt, i.uv, 0).rgb);
    if (coc_c < 0.35)
        return float4(sharp, 1.0);

    int taps = int(g_bias.z);
    float inv_squeeze = 1.0 / max(g_shape.w, 0.25);
    float jitter_ang = ign_noise(i.pos.xy) * 6.28318530718;
    float tap_spacing = sqrt(3.14159265 / max(float(taps), 1.0)) * coc_c * max(1.0, inv_squeeze);
    float max_lod = max(g_pass.w, 0.0);
    float base_lod = clamp(log2(max(tap_spacing * 0.9, 1.0)), 0.0, max_lod);

    float3 sum_rgb = float3(0.0, 0.0, 0.0);
    float sum_w = 0.0;
    float active_taps = 0.0;
    [loop] for (int k = 0; k < taps; ++k) {
        float r_n = sqrt((float(k) + 0.5) / float(taps));
        float theta = float(k) * 2.39996322973 + jitter_ang;
        float pr = poly_radius(theta, g_shape.y, g_shape.z);
        float2 ap = float2(cos(theta), sin(theta)) * (r_n * pr);
        if (catseye_clipped(ap, i.uv))
            continue;
        active_taps += 1.0;
        float2 off = float2(ap.x * inv_squeeze, ap.y) * coc_c;
        float2 uv_s = clamp(i.uv + off * g_size.zw, g_size.zw * 0.5, 1.0 - g_size.zw * 0.5);
        float coc_s = t1.SampleLevel(s_pt, uv_s, 0).r;
        // Reject foreground occluders and significantly closer sharp planes.
        if (coc_s < -0.25 || coc_s < coc_c * 0.45 - 1.0)
            continue;
        float w = smoothstep(0.0, 1.0, coc_s);
        float lod = min(base_lod, log2(max(coc_s * 0.65, 1.0)));
        float3 s_col;
        if (lod <= 0.05 || max_lod <= 0.5) {
            s_col = apply_highlight_boost(sanitize_hdr(t0.SampleLevel(s_lin, uv_s, 0).rgb));
        } else if (lod < 1.0) {
            float3 full_c = apply_highlight_boost(sanitize_hdr(t0.SampleLevel(s_lin, uv_s, 0).rgb));
            float4 m = t2.SampleLevel(s_lin, uv_s, 0.0);
            float3 mip_c = (m.a > 1e-4) ? sanitize_hdr(m.rgb / m.a) : full_c;
            s_col = lerp(full_c, mip_c, lod);
        } else {
            float4 m = t2.SampleLevel(s_lin, uv_s, min(lod - 1.0, max_lod - 1.0));
            s_col = (m.a > 1e-4)
                        ? sanitize_hdr(m.rgb / m.a)
                        : apply_highlight_boost(sanitize_hdr(t0.SampleLevel(s_lin, uv_s, 0).rgb));
        }
        sum_rgb += s_col * w;
        sum_w += w;
    }
    if (sum_w <= 1e-5)
        return float4(0.0, 0.0, 0.0, 0.0);
    // H3: Output premultiplied (rgb * alpha, alpha) so Pull-Push bilinear filtering
    // never darkens disoccluded holes adjacent to foreground silhouettes.
    float alpha = saturate(sum_w / max(active_taps, 1.0));
    float3 avg_rgb = sum_rgb / sum_w;
    return float4(avg_rgb * alpha, alpha);
}

// Post-gather 3x3 CoC-aware tent flood-fill / de-speckle pass to bridge any remaining
// IGN grain at high CoC while leaving focus-plane boundaries razor-sharp.
// g_pass.z < 0.5: BG mode (t0 = bg_gather premul, t1 = coc); >= 0.5: FG mode (t0 = fg_gather premul).
float4 ps_tent_smooth(VsOut i) : SV_Target {
    float4 center = t0.SampleLevel(s_pt, i.uv, 0);
    if (g_pass.z < 0.5) {
        float c_coc = t1.SampleLevel(s_pt, i.uv, 0).r;
        if (c_coc < 1.0)
            return center;
        float coc_tol = max(c_coc * 0.35, 2.0);
        float4 acc = float4(0.0, 0.0, 0.0, 0.0);
        float wsum = 0.0;
        [unroll] for (int dy = -1; dy <= 1; ++dy) {
            [unroll] for (int dx = -1; dx <= 1; ++dx) {
                float tw = (dx == 0 ? 2.0 : 1.0) * (dy == 0 ? 2.0 : 1.0);
                float2 uv_n = clamp(i.uv + float2(float(dx), float(dy)) * g_size.zw,
                                    g_size.zw * 0.5, 1.0 - g_size.zw * 0.5);
                float n_coc = t1.SampleLevel(s_pt, uv_n, 0).r;
                if (n_coc >= 0.5 && abs(n_coc - c_coc) <= coc_tol) {
                    acc += t0.SampleLevel(s_pt, uv_n, 0) * tw;
                    wsum += tw;
                }
            }
        }
        float4 smooth_v = (wsum > 1e-4) ? (acc / wsum) : center;
        float blend = smoothstep(1.0, 2.5, c_coc);
        return lerp(center, smooth_v, blend);
    }
    float4 acc = float4(0.0, 0.0, 0.0, 0.0);
    [unroll] for (int dy = -1; dy <= 1; ++dy) {
        [unroll] for (int dx = -1; dx <= 1; ++dx) {
            float tw = (dx == 0 ? 2.0 : 1.0) * (dy == 0 ? 2.0 : 1.0);
            float2 uv_n = clamp(i.uv + float2(float(dx), float(dy)) * g_size.zw,
                                g_size.zw * 0.5, 1.0 - g_size.zw * 0.5);
            acc += t0.SampleLevel(s_pt, uv_n, 0) * tw;
        }
    }
    return acc * (1.0 / 16.0);
}
)HLSL";

constexpr char kShaderStages45[] = R"HLSL(
// Stage 3B Pull: 2x2 premultiplied alpha-weighted downsample to propagate valid BG radiance.
float4 ps_pull(VsOut i) : SV_Target {
    float2 step_uv = g_pass.xy;
    float2 o = step_uv * 0.5;
    float4 c0 = t0.SampleLevel(s_pt, clamp(i.uv + float2(-o.x, -o.y), 0.0, 1.0), 0);
    float4 c1 = t0.SampleLevel(s_pt, clamp(i.uv + float2( o.x, -o.y), 0.0, 1.0), 0);
    float4 c2 = t0.SampleLevel(s_pt, clamp(i.uv + float2(-o.x,  o.y), 0.0, 1.0), 0);
    float4 c3 = t0.SampleLevel(s_pt, clamp(i.uv + float2( o.x,  o.y), 0.0, 1.0), 0);
    float3 sum_rgb = c0.rgb + c1.rgb + c2.rgb + c3.rgb;
    float sum_a = c0.a + c1.a + c2.a + c3.a;
    if (sum_a <= 1e-5)
        return float4(0.0, 0.0, 0.0, 0.0);
    float out_a = saturate(1.0 - (1.0 - c0.a) * (1.0 - c1.a) * (1.0 - c2.a) * (1.0 - c3.a));
    float3 avg_rgb = sum_rgb / sum_a;
    return float4(avg_rgb * out_a, out_a);
}

// Stage 3B Push: Upsample premultiplied coarse Pull-Push level underneath fine level.
// t0 = fine (premultiplied), t1 = coarse (premultiplied).
float4 ps_push(VsOut i) : SV_Target {
    float4 fine = t0.SampleLevel(s_pt, i.uv, 0);
    float4 coarse = t1.SampleLevel(s_lin, i.uv, 0);
    float3 fine_rgb = (fine.a > 1e-5) ? (fine.rgb / fine.a) : float3(0.0, 0.0, 0.0);
    float3 coarse_rgb = (coarse.a > 1e-5) ? (coarse.rgb / coarse.a) : fine_rgb;
    float3 filled_rgb = (coarse.a > 1e-5) ? lerp(coarse_rgb, fine_rgb, fine.a) : fine_rgb;
    float filled_a = saturate(fine.a + (1.0 - fine.a) * coarse.a);
    if (g_pass.z > 0.5) {
        // Final full-res push outputs straight RGB + coverage alpha honoring pull_push_strength.
        float s = g_bokeh.w;
        float out_a = lerp(fine.a, filled_a, s);
        float3 out_rgb = lerp(fine_rgb, filled_rgb, s);
        return float4(out_rgb, out_a);
    }
    return float4(filled_rgb * filled_a, filled_a);
}

// Stage 4: Foreground scatter-as-gather driven by dilated tile min_coc, with IGN rotation
// and tap-spacing mip LOD selection from the CoC-masked FG HDR mip chain (t3).
// Outputs premultiplied (fg_rgb * fg_alpha, fg_alpha) in RGBA16F.
float4 ps_fg_gather(VsOut i) : SV_Target {
    float2 tile_v = t2.SampleLevel(s_pt, i.uv, 0).rg;
    float max_fg_r = -tile_v.x;
    if (max_fg_r <= 0.5)
        return float4(0.0, 0.0, 0.0, 0.0);

    int taps = int(g_bias.w);
    float inv_squeeze = 1.0 / max(g_shape.w, 0.25);
    float jitter_ang = ign_noise(i.pos.xy + float2(17.0, 31.0)) * 6.28318530718;
    float tap_spacing = sqrt(3.14159265 / max(float(taps), 1.0)) * max_fg_r * max(1.0, inv_squeeze);
    float max_lod = max(g_pass.w, 0.0);
    float base_lod = clamp(log2(max(tap_spacing * 0.9, 1.0)), 0.0, max_lod);

    float3 sum_rgb = float3(0.0, 0.0, 0.0);
    float sum_col_w = 0.0;
    float sum_cov = 0.0;
    float active_taps = 0.0;
    [loop] for (int k = 0; k < taps; ++k) {
        float r_n = sqrt((float(k) + 0.5) / float(taps));
        float theta = float(k) * 2.39996322973 + jitter_ang;
        float pr = poly_radius(theta, g_shape.y, g_shape.z);
        float2 ap = float2(cos(theta), sin(theta)) * (r_n * pr);
        if (catseye_clipped(ap, i.uv))
            continue;
        active_taps += 1.0;
        float2 off = float2(ap.x * inv_squeeze, ap.y) * max_fg_r;
        float2 uv_s = clamp(i.uv + off * g_size.zw, g_size.zw * 0.5, 1.0 - g_size.zw * 0.5);
        float coc_s = t1.SampleLevel(s_pt, uv_s, 0).r;
        float fg_r = -coc_s;
        float tap_r = r_n * max_fg_r;
        if (fg_r <= 0.5 || tap_r > fg_r + 0.75)
            continue;
        float edge_w = smoothstep(fg_r + 0.75, max(0.0, fg_r - 0.75), tap_r);
        float area_comp = clamp((max_fg_r * max_fg_r) / max(fg_r * fg_r, 1.0), 1.0, 12.0);
        float lod = min(base_lod, log2(max(fg_r * 0.65, 1.0)));
        float3 s_col;
        if (lod <= 0.05 || max_lod <= 0.5) {
            s_col = apply_highlight_boost(sanitize_hdr(t0.SampleLevel(s_lin, uv_s, 0).rgb));
        } else if (lod < 1.0) {
            float3 full_c = apply_highlight_boost(sanitize_hdr(t0.SampleLevel(s_lin, uv_s, 0).rgb));
            float4 m = t3.SampleLevel(s_lin, uv_s, 0.0);
            float3 mip_c = (m.a > 1e-4) ? sanitize_hdr(m.rgb / m.a) : full_c;
            s_col = lerp(full_c, mip_c, lod);
        } else {
            float4 m = t3.SampleLevel(s_lin, uv_s, min(lod - 1.0, max_lod - 1.0));
            s_col = (m.a > 1e-4)
                        ? sanitize_hdr(m.rgb / m.a)
                        : apply_highlight_boost(sanitize_hdr(t0.SampleLevel(s_lin, uv_s, 0).rgb));
        }
        float w_c = edge_w * area_comp;
        sum_rgb += s_col * w_c;
        sum_col_w += w_c;
        sum_cov += w_c;
    }
    if (sum_col_w <= 1e-5)
        return float4(0.0, 0.0, 0.0, 0.0);
    float fg_alpha = saturate(sum_cov / max(active_taps, 1.0));
    float3 fg_color = sum_rgb / sum_col_w;
    return float4(fg_color * fg_alpha, fg_alpha);
}

// Stage 5: Scene-linear RGBA16F composite (sharp + Pull-Push BG + premultiplied FG bokeh).
// t0 = hdr_src, t1 = coc, t2 = bg_filled, t3 = fg_gather.
float4 ps_composite(VsOut i) : SV_Target {
    float3 sharp = sanitize_hdr(t0.SampleLevel(s_pt, i.uv, 0).rgb);
    float coc = t1.SampleLevel(s_pt, i.uv, 0).r;
    float4 bg = t2.SampleLevel(s_pt, i.uv, 0);
    float4 fg = t3.SampleLevel(s_pt, i.uv, 0);

    float3 base = sharp;
    if (coc >= 0.35) {
        float bg_t = smoothstep(0.35, 1.8, coc) * bg.a;
        base = lerp(sharp, bg.rgb, bg_t);
    } else if (coc < -0.25 && bg.a > 1e-4) {
        // Under blurred foreground silhouette edges, reveal Pull-Push filled background.
        float under_t = smoothstep(-0.25, -1.5, coc) * g_bokeh.w * saturate(bg.a);
        base = lerp(sharp, bg.rgb, under_t);
    }
    float3 out_rgb = fg.rgb + base * (1.0 - saturate(fg.a));
    return float4(sanitize_hdr(out_rgb), 1.0);
}
)HLSL";

struct DofConstants {
    float size[4];
    float tile[4];
    float lens[4];
    float shape[4];
    float bokeh[4];
    float bias[4];
    float inv_z[4];
    float depth[4];
    float pass[4];
};
static_assert(sizeof(DofConstants) % 16 == 0, "DofConstants alignment");

bool compile_shader(const std::string& src, const char* entry, const char* target,
                    ComPtr<ID3DBlob>& blob) noexcept {
    ComPtr<ID3DBlob> err;
    const HRESULT hr = D3DCompile(src.data(), src.size(), "dolly_optical_dof", nullptr, nullptr,
                                  entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                                  blob.GetAddressOf(), err.GetAddressOf());
    return SUCCEEDED(hr) && blob != nullptr;
}

bool create_rt(ID3D11Device* device, std::uint32_t w, std::uint32_t h, DXGI_FORMAT fmt,
               ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11RenderTargetView>& rtv,
               ComPtr<ID3D11ShaderResourceView>& srv, std::size_t& bytes_out) noexcept {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&td, nullptr, tex.GetAddressOf())) ||
        FAILED(device->CreateRenderTargetView(tex.Get(), nullptr, rtv.GetAddressOf())) ||
        FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf()))) {
        dolly::dx11::device_sentinel().check_alive(device, "optical_dof_rt");
        return false;
    }
    const std::size_t bpp =
        (fmt == DXGI_FORMAT_R16_FLOAT) ? 2u : (fmt == DXGI_FORMAT_R16G16_FLOAT ? 4u : 8u);
    bytes_out += std::size_t(w) * std::size_t(h) * bpp;
    return true;
}

void write_cb(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Buffer* cb,
              const DofConstants& k) noexcept {
    D3D11_MAPPED_SUBRESOURCE m{};
    const HRESULT hr = ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    if (SUCCEEDED(hr)) {
        std::memcpy(m.pData, &k, sizeof(k));
        ctx->Unmap(cb, 0);
    } else {
        dolly::dx11::device_sentinel().check_result(hr, device, "optical_dof_cb");
    }
}

void draw_pass(ID3D11DeviceContext* ctx, ID3D11VertexShader* vs, ID3D11PixelShader* ps,
               ID3D11RenderTargetView* rtv, std::uint32_t w, std::uint32_t h,
               ID3D11ShaderResourceView* s0, ID3D11ShaderResourceView* s1 = nullptr,
               ID3D11ShaderResourceView* s2 = nullptr,
               ID3D11ShaderResourceView* s3 = nullptr) noexcept {
    ID3D11ShaderResourceView* clear_srvs[4]{};
    ctx->PSSetShaderResources(0, 4, clear_srvs);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp{};
    vp.Width = float(w);
    vp.Height = float(h);
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
    ctx->VSSetShader(vs, nullptr, 0);
    ctx->PSSetShader(ps, nullptr, 0);
    ID3D11ShaderResourceView* srvs[4]{s0, s1, s2, s3};
    ctx->PSSetShaderResources(0, 4, srvs);
    ctx->Draw(3, 0);
    ctx->PSSetShaderResources(0, 4, clear_srvs);
    ID3D11RenderTargetView* no_rtv = nullptr;
    ctx->OMSetRenderTargets(1, &no_rtv, nullptr);
}

}  // namespace

bool Engine::ensure_shaders(ID3D11Device* device) noexcept {
    if (!dolly::dx11::device_sentinel().check_alive(device, "optical_dof_shaders"))
        return false;
    if (device_.Get() == device && vs_full_ && ps_composite_)
        return true;
    release();
    device_ = device;
    try {
        std::string src;
        src.reserve(sizeof(kShaderHeader) + sizeof(kShaderStages123) + sizeof(kShaderStages45));
        src.append(kShaderHeader);
        src.append(kShaderStages123);
        src.append(kShaderStages45);

        ComPtr<ID3DBlob> b;
        if (!compile_shader(src, "vs_full", "vs_5_0", b) ||
            FAILED(device->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr,
                                              vs_full_.GetAddressOf()))) {
            release();
            return false;
        }
        auto make_ps = [&](const char* entry, ComPtr<ID3D11PixelShader>& out) {
            ComPtr<ID3DBlob> pb;
            return compile_shader(src, entry, "ps_5_0", pb) &&
                   SUCCEEDED(device->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(),
                                                       nullptr, out.GetAddressOf()));
        };
        if (!make_ps("ps_coc", ps_coc_) || !make_ps("ps_tile_minmax", ps_tile_minmax_) ||
            !make_ps("ps_tile_dilate", ps_tile_dilate_) ||
            !make_ps("ps_prefilter_bg", ps_prefilter_bg_) ||
            !make_ps("ps_prefilter_fg", ps_prefilter_fg_) ||
            !make_ps("ps_mip_down", ps_mip_down_) ||
            !make_ps("ps_bg_gather", ps_bg_gather_) ||
            !make_ps("ps_tent_smooth", ps_tent_smooth_) || !make_ps("ps_pull", ps_pull_) ||
            !make_ps("ps_push", ps_push_) || !make_ps("ps_fg_gather", ps_fg_gather_) ||
            !make_ps("ps_composite", ps_composite_)) {
            release();
            return false;
        }
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(DofConstants);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device->CreateBuffer(&bd, nullptr, cb_.GetAddressOf()))) {
            release();
            return false;
        }
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device->CreateSamplerState(&sd, samp_point_.GetAddressOf()))) {
            release();
            return false;
        }
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        if (FAILED(device->CreateSamplerState(&sd, samp_linear_.GetAddressOf()))) {
            release();
            return false;
        }
        return true;
    } catch (...) {
        release();
        return false;
    }
}

bool Engine::ensure_surfaces(ID3D11Device* device, std::uint32_t width,
                             std::uint32_t height) noexcept {
    if (width == 0 || height == 0 || width > 16384 || height > 16384)
        return false;
    if (device_.Get() == device && out_srv_ && width_ == width && height_ == height)
        return true;
    release_surfaces();
    std::size_t bytes = 0;
    tile_w_ = (width + 15u) / 16u;
    tile_h_ = (height + 15u) / 16u;

    if (!create_rt(device, width, height, DXGI_FORMAT_R16_FLOAT, coc_tex_, coc_rtv_, coc_srv_,
                   bytes) ||
        !create_rt(device, tile_w_, tile_h_, DXGI_FORMAT_R16G16_FLOAT, tile_tex_, tile_rtv_,
                   tile_srv_, bytes) ||
        !create_rt(device, tile_w_, tile_h_, DXGI_FORMAT_R16G16_FLOAT, tile_dil_tex_,
                   tile_dil_rtv_, tile_dil_srv_, bytes) ||
        !create_rt(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, bg_tex_, bg_rtv_,
                   bg_srv_, bytes) ||
        !create_rt(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, bg_fill_tex_,
                   bg_fill_rtv_, bg_fill_srv_, bytes) ||
        !create_rt(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, fg_tex_, fg_rtv_,
                   fg_srv_, bytes) ||
        !create_rt(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, out_tex_, out_rtv_,
                   out_srv_, bytes)) {
        release_surfaces();
        return false;
    }

    std::uint32_t pw = width;
    std::uint32_t ph = height;
    for (int l = 0; l < kPyramidLevels; ++l) {
        pw = (std::max)(1u, (pw + 1u) / 2u);
        ph = (std::max)(1u, (ph + 1u) / 2u);
        pyr_w_[l] = pw;
        pyr_h_[l] = ph;
        if (!create_rt(device, pw, ph, DXGI_FORMAT_R16G16B16A16_FLOAT, pull_tex_[l], pull_rtv_[l],
                       pull_srv_[l], bytes) ||
            !create_rt(device, pw, ph, DXGI_FORMAT_R16G16B16A16_FLOAT, push_tex_[l], push_rtv_[l],
                       push_srv_[l], bytes)) {
            release_surfaces();
            return false;
        }
    }

    // Half-res 4-level premultiplied CoC-masked HDR mip pyramids (1/2 .. 1/16).
    const std::uint32_t mw0 = (std::max)(1u, (width + 1u) / 2u);
    const std::uint32_t mh0 = (std::max)(1u, (height + 1u) / 2u);
    int levels = 1;
    while (levels < kMipLevels && (((mw0 >> levels) > 0) || ((mh0 >> levels) > 0)))
        ++levels;
    mip_levels_ = levels;
    auto create_mip_chain = [&](ComPtr<ID3D11Texture2D>& tex,
                                ComPtr<ID3D11ShaderResourceView>& full_srv,
                                ComPtr<ID3D11RenderTargetView>* rtvs,
                                ComPtr<ID3D11ShaderResourceView>* lvl_srvs) -> bool {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = mw0;
        td.Height = mh0;
        td.MipLevels = UINT(levels);
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&td, nullptr, tex.GetAddressOf())))
            return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = td.Format;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MostDetailedMip = 0;
        sd.Texture2D.MipLevels = UINT(levels);
        if (FAILED(device->CreateShaderResourceView(tex.Get(), &sd, full_srv.GetAddressOf())))
            return false;
        std::uint32_t lw = mw0, lh = mh0;
        for (int l = 0; l < levels; ++l) {
            mip_w_[l] = lw;
            mip_h_[l] = lh;
            D3D11_RENDER_TARGET_VIEW_DESC rd{};
            rd.Format = td.Format;
            rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            rd.Texture2D.MipSlice = UINT(l);
            if (FAILED(device->CreateRenderTargetView(tex.Get(), &rd, rtvs[l].GetAddressOf())))
                return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC lsd{};
            lsd.Format = td.Format;
            lsd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            lsd.Texture2D.MostDetailedMip = UINT(l);
            lsd.Texture2D.MipLevels = 1;
            if (FAILED(device->CreateShaderResourceView(tex.Get(), &lsd, lvl_srvs[l].GetAddressOf())))
                return false;
            bytes += std::size_t(lw) * std::size_t(lh) * 8u;
            lw = (std::max)(1u, lw / 2u);
            lh = (std::max)(1u, lh / 2u);
        }
        return true;
    };
    if (!create_mip_chain(bg_mip_tex_, bg_mip_srv_, bg_mip_rtv_, bg_mip_lvl_srv_) ||
        !create_mip_chain(fg_mip_tex_, fg_mip_srv_, fg_mip_rtv_, fg_mip_lvl_srv_)) {
        release_surfaces();
        return false;
    }
    width_ = width;
    height_ = height;
    vram_bytes_ = bytes;
    return true;
}

ID3D11ShaderResourceView* Engine::render(ID3D11Device* device, ID3D11DeviceContext* context,
                                         ID3D11ShaderResourceView* hdr_srv,
                                         ID3D11ShaderResourceView* depth_srv,
                                         std::uint32_t width, std::uint32_t height,
                                         const optical_dof::Settings& settings,
                                         const DepthInputs& depth_inputs) noexcept {
    if (!device || !context || !hdr_srv || !depth_srv || !settings.enabled() || width == 0 ||
        height == 0)
        return nullptr;
    if (!dolly::dx11::device_sentinel().check_alive(device, "optical_dof_render"))
        return nullptr;
    if (!ensure_shaders(device) || !ensure_surfaces(device, width, height))
        return nullptr;
    idle_frames_ = 0;

    StateScope scope(context);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    context->OMSetDepthStencilState(nullptr, 0);
    context->RSSetState(nullptr);
    ID3D11Buffer* cbs[1]{cb_.Get()};
    context->PSSetConstantBuffers(0, 1, cbs);
    ID3D11SamplerState* samps[2]{samp_point_.Get(), samp_linear_.Get()};
    context->PSSetSamplers(0, 2, samps);

    float focus_dist = settings.focus_distance;
    if (settings.rack_link() && depth_inputs.focus_override_active &&
        std::isfinite(depth_inputs.focus_override) && depth_inputs.focus_override >= 10.0f) {
        focus_dist = optical_dof::clamp_f(depth_inputs.focus_override, optical_dof::kMinFocusDist,
                                          optical_dof::kMaxFocusDist);
    }

    const int taps_bg = (settings.quality == optical_dof::kQualityDraft)
                            ? 16
                            : (settings.quality == optical_dof::kQualityCinema ? 36 : 24);
    const int taps_fg = (settings.quality == optical_dof::kQualityDraft)
                            ? 20
                            : (settings.quality == optical_dof::kQualityCinema ? 44 : 30);

    DofConstants k{};
    k.size[0] = float(width);
    k.size[1] = float(height);
    k.size[2] = 1.0f / float(width);
    k.size[3] = 1.0f / float(height);
    k.tile[0] = float(tile_w_);
    k.tile[1] = float(tile_h_);
    k.tile[2] = 1.0f / float(tile_w_);
    k.tile[3] = 1.0f / float(tile_h_);
    k.lens[0] = settings.aperture_fstop;
    k.lens[1] = settings.focal_length_mm;
    k.lens[2] = focus_dist;
    k.lens[3] = settings.sensor_width_mm;
    k.shape[0] = settings.max_coc_px;
    k.shape[1] = float(settings.blades);
    k.shape[2] = settings.blade_rotation * 0.01745329252f;
    k.shape[3] = settings.anamorphic_squeeze;
    k.bokeh[0] = settings.catseye_enabled() ? settings.catseye_strength : 0.0f;
    k.bokeh[1] = settings.bokeh_highlight_boost;
    k.bokeh[2] = settings.bokeh_threshold;
    k.bokeh[3] = settings.pull_push_strength;
    k.bias[0] = settings.near_bias;
    k.bias[1] = settings.far_bias;
    k.bias[2] = float(taps_bg);
    k.bias[3] = float(taps_fg);
    for (int i = 0; i < 4; ++i)
        k.inv_z[i] = depth_inputs.inv_z[i];
    k.depth[0] = depth_inputs.vp_min;
    k.depth[1] = depth_inputs.vp_max;
    k.depth[2] = depth_inputs.reversed_z ? 1.0f : 0.0f;
    k.depth[3] = depth_inputs.has_projection ? 1.0f : 0.0f;

    // Stage 1: CoC
    write_cb(device, context, cb_.Get(), k);
    draw_pass(context, vs_full_.Get(), ps_coc_.Get(), coc_rtv_.Get(), width, height, depth_srv);

    // Stage 2A & 2B: 1/16 tile min/max + 5x5 dilate
    draw_pass(context, vs_full_.Get(), ps_tile_minmax_.Get(), tile_rtv_.Get(), tile_w_, tile_h_,
              coc_srv_.Get());
    draw_pass(context, vs_full_.Get(), ps_tile_dilate_.Get(), tile_dil_rtv_.Get(), tile_w_,
              tile_h_, tile_srv_.Get());

    // Stage 2C: Build half-res CoC-masked premultiplied BG & FG HDR mip chains.
    draw_pass(context, vs_full_.Get(), ps_prefilter_bg_.Get(), bg_mip_rtv_[0].Get(), mip_w_[0],
              mip_h_[0], hdr_srv, coc_srv_.Get());
    draw_pass(context, vs_full_.Get(), ps_prefilter_fg_.Get(), fg_mip_rtv_[0].Get(), mip_w_[0],
              mip_h_[0], hdr_srv, coc_srv_.Get());
    for (int l = 1; l < mip_levels_; ++l) {
        k.pass[0] = 1.0f / float(mip_w_[l - 1]);
        k.pass[1] = 1.0f / float(mip_h_[l - 1]);
        k.pass[2] = 0.0f;
        k.pass[3] = 0.0f;
        write_cb(device, context, cb_.Get(), k);
        draw_pass(context, vs_full_.Get(), ps_mip_down_.Get(), bg_mip_rtv_[l].Get(), mip_w_[l],
                  mip_h_[l], bg_mip_lvl_srv_[l - 1].Get());
        draw_pass(context, vs_full_.Get(), ps_mip_down_.Get(), fg_mip_rtv_[l].Get(), mip_w_[l],
                  mip_h_[l], fg_mip_lvl_srv_[l - 1].Get());
    }

    // Stage 3A: Background gather (IGN-rotated, mip-selected) -> 3x3 CoC-aware tent smooth.
    k.pass[0] = 1.0f / float(width);
    k.pass[1] = 1.0f / float(height);
    k.pass[2] = 0.0f;
    k.pass[3] = float(mip_levels_);
    write_cb(device, context, cb_.Get(), k);
    draw_pass(context, vs_full_.Get(), ps_bg_gather_.Get(), bg_rtv_.Get(), width, height, hdr_srv,
              coc_srv_.Get(), bg_mip_srv_.Get());
    draw_pass(context, vs_full_.Get(), ps_tent_smooth_.Get(), bg_fill_rtv_.Get(), width, height,
              bg_srv_.Get(), coc_srv_.Get());

    // Stage 3B Pull: 4-level downsample pyramid (bg_smooth -> pull[0..3])
    ID3D11ShaderResourceView* prev_srv = bg_fill_srv_.Get();
    std::uint32_t prev_w = width;
    std::uint32_t prev_h = height;
    for (int l = 0; l < kPyramidLevels; ++l) {
        k.pass[0] = 1.0f / float(prev_w);
        k.pass[1] = 1.0f / float(prev_h);
        k.pass[2] = 0.0f;
        k.pass[3] = 0.0f;
        write_cb(device, context, cb_.Get(), k);
        draw_pass(context, vs_full_.Get(), ps_pull_.Get(), pull_rtv_[l].Get(), pyr_w_[l],
                  pyr_h_[l], prev_srv);
        prev_srv = pull_srv_[l].Get();
        prev_w = pyr_w_[l];
        prev_h = pyr_h_[l];
    }

    // Stage 3B Push: Upsample coarse -> fine (pull[3] -> push[2..0] -> bg_rtv_ final straight BG).
    ID3D11ShaderResourceView* coarse_srv = pull_srv_[kPyramidLevels - 1].Get();
    for (int l = kPyramidLevels - 2; l >= 0; --l) {
        k.pass[0] = 1.0f / float(pyr_w_[l]);
        k.pass[1] = 1.0f / float(pyr_h_[l]);
        k.pass[2] = 0.0f;
        k.pass[3] = 0.0f;
        write_cb(device, context, cb_.Get(), k);
        draw_pass(context, vs_full_.Get(), ps_push_.Get(), push_rtv_[l].Get(), pyr_w_[l],
                  pyr_h_[l], pull_srv_[l].Get(), coarse_srv);
        coarse_srv = push_srv_[l].Get();
    }
    // Final push writes straight RGB + coverage into bg_rtv_, freeing bg_fill_rtv_ for FG tent.
    k.pass[0] = 1.0f / float(width);
    k.pass[1] = 1.0f / float(height);
    k.pass[2] = 1.0f;
    k.pass[3] = 0.0f;
    write_cb(device, context, cb_.Get(), k);
    draw_pass(context, vs_full_.Get(), ps_push_.Get(), bg_rtv_.Get(), width, height,
              bg_fill_srv_.Get(), coarse_srv);

    // Stage 4A & 4B: Foreground gather (IGN-rotated, mip-selected) -> 3x3 tent smooth in bg_fill.
    k.pass[0] = 1.0f / float(width);
    k.pass[1] = 1.0f / float(height);
    k.pass[2] = 1.0f;
    k.pass[3] = float(mip_levels_);
    write_cb(device, context, cb_.Get(), k);
    draw_pass(context, vs_full_.Get(), ps_fg_gather_.Get(), fg_rtv_.Get(), width, height, hdr_srv,
              coc_srv_.Get(), tile_dil_srv_.Get(), fg_mip_srv_.Get());
    draw_pass(context, vs_full_.Get(), ps_tent_smooth_.Get(), bg_fill_rtv_.Get(), width, height,
              fg_srv_.Get(), coc_srv_.Get());

    // Stage 5: Linear HDR composite (t2 = final BG in bg_srv_, t3 = smoothed FG in bg_fill_srv_)
    draw_pass(context, vs_full_.Get(), ps_composite_.Get(), out_rtv_.Get(), width, height, hdr_srv,
              coc_srv_.Get(), bg_srv_.Get(), bg_fill_srv_.Get());

    return out_srv_.Get();
}

bool Engine::note_idle_frame() noexcept {
    if (vram_bytes_ == 0)
        return false;
    ++idle_frames_;
    if (idle_frames_ >= kIdleReclaimFrames) {
        release_surfaces();
        idle_frames_ = 0;
        return true;
    }
    return false;
}

void Engine::release_surfaces() noexcept {
    coc_srv_.Reset();
    coc_rtv_.Reset();
    coc_tex_.Reset();
    tile_srv_.Reset();
    tile_rtv_.Reset();
    tile_tex_.Reset();
    tile_dil_srv_.Reset();
    tile_dil_rtv_.Reset();
    tile_dil_tex_.Reset();
    bg_srv_.Reset();
    bg_rtv_.Reset();
    bg_tex_.Reset();
    bg_fill_srv_.Reset();
    bg_fill_rtv_.Reset();
    bg_fill_tex_.Reset();
    for (int l = 0; l < kPyramidLevels; ++l) {
        pull_srv_[l].Reset();
        pull_rtv_[l].Reset();
        pull_tex_[l].Reset();
        push_srv_[l].Reset();
        push_rtv_[l].Reset();
        push_tex_[l].Reset();
        pyr_w_[l] = 0;
        pyr_h_[l] = 0;
    }
    for (int l = 0; l < kMipLevels; ++l) {
        bg_mip_lvl_srv_[l].Reset();
        bg_mip_rtv_[l].Reset();
        fg_mip_lvl_srv_[l].Reset();
        fg_mip_rtv_[l].Reset();
        mip_w_[l] = 0;
        mip_h_[l] = 0;
    }
    bg_mip_srv_.Reset();
    bg_mip_tex_.Reset();
    fg_mip_srv_.Reset();
    fg_mip_tex_.Reset();
    mip_levels_ = 0;
    fg_srv_.Reset();
    fg_rtv_.Reset();
    fg_tex_.Reset();
    out_srv_.Reset();
    out_rtv_.Reset();
    out_tex_.Reset();
    width_ = height_ = tile_w_ = tile_h_ = 0;
    vram_bytes_ = 0;
}

void Engine::release() noexcept {
    release_surfaces();
    samp_linear_.Reset();
    samp_point_.Reset();
    cb_.Reset();
    ps_composite_.Reset();
    ps_fg_gather_.Reset();
    ps_push_.Reset();
    ps_pull_.Reset();
    ps_tent_smooth_.Reset();
    ps_bg_gather_.Reset();
    ps_mip_down_.Reset();
    ps_prefilter_fg_.Reset();
    ps_prefilter_bg_.Reset();
    ps_tile_dilate_.Reset();
    ps_tile_minmax_.Reset();
    ps_coc_.Reset();
    vs_full_.Reset();
    device_.Reset();
    idle_frames_ = 0;
}

}  // namespace optical_dof_dx11
