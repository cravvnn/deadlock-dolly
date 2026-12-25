#pragma once
// Shared scene-linear Output Display Transform (ODT) and 3D-LUT shaper HLSL
// helpers used by both dolly_linear_accum_dx11.cpp (W3-1 scene-linear shutter
// resolve) and dolly_post_fx_dx11.cpp (W3-1 pre-tonemap Post-FX + W3-2 Optical
// DOF). Kept compact (< 4 KB) so callers stay well below MSVC C2026 (16 KB).
// Do not wrap this header in a namespace named `dolly`.

#include <cstdint>

namespace odt_hlsl {

inline constexpr std::uint32_t kOdtDeadlockMatch = 0;
inline constexpr std::uint32_t kOdtAgX = 1;
inline constexpr std::uint32_t kOdtAces = 2;
inline constexpr std::uint32_t kOdtCustomLut = 3;
inline constexpr std::uint32_t kOdtMax = 3;

inline constexpr std::uint32_t kShaperSrgb = 0;
inline constexpr std::uint32_t kShaperAgxLog = 1;
inline constexpr std::uint32_t kShaperAcesCct = 2;
inline constexpr std::uint32_t kShaperMax = 2;

inline const char* odt_mode_name(std::uint32_t mode) noexcept {
    switch (mode) {
    case kOdtAgX:
        return "agx";
    case kOdtAces:
        return "aces";
    case kOdtCustomLut:
        return "custom_lut";
    default:
        return "deadlock";
    }
}

inline const char* shaper_name(std::uint32_t shaper) noexcept {
    switch (shaper) {
    case kShaperAgxLog:
        return "agx_log";
    case kShaperAcesCct:
        return "acescct";
    default:
        return "srgb";
    }
}

// Reusable HLSL snippet defining:
//   float3 odt_sanitize_linear(float3 c)
//   float3 odt_to_srgb(float3 c)
//   float3 odt_deadlock(float3 lin)
//   float3 odt_agx(float3 lin)
//   float3 odt_aces(float3 lin)
//   float3 odt_shape_for_lut(float3 lin, float shaper_mode)
//   float3 odt_apply(float3 lin, float odt_mode)
inline constexpr char kOdtHelpers[] = R"(
float3 odt_sanitize_linear(float3 c) {
    c = (isnan(c) || isinf(c)) ? float3(0.0, 0.0, 0.0) : c;
    return max(c, 0.0);
}
float3 odt_to_srgb(float3 c) {
    c = saturate(c);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}
// Filmic Deadlock SDR match (soft toe + highlight roll-off, neutral hue).
float3 odt_deadlock(float3 x) {
    x = odt_sanitize_linear(x);
    float3 a = x * (2.51 * x + 0.03);
    float3 b = x * (2.43 * x + 0.59) + 0.14;
    return odt_to_srgb(saturate(a / max(b, 1e-5)));
}
// Troy Sobotka AgX (inset -> log2 [-12.47393, +4.026069] -> 6th-order sigmoid -> outset).
float3 odt_agx_sigmoid(float3 x) {
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return + 15.5     * x4 * x2
           - 40.14    * x4 * x
           + 31.96    * x4
           - 6.868    * x2 * x
           + 0.4298   * x2
           + 0.1191   * x
           - 0.00232;
}
float3 odt_agx(float3 lin) {
    lin = odt_sanitize_linear(lin);
    const float3x3 agx_inset = float3x3(
        0.842479062253094,  0.0784335999999992, 0.0792237451477643,
        0.0423282422610123, 0.878468636469772,  0.0791661274605434,
        0.0423756549057051, 0.0784336,          0.879142973793104);
    const float3x3 agx_outset = float3x3(
         1.19687900512017,   -0.0980208811401368, -0.0990297440797205,
        -0.0528968517574562,  1.15190312990417,   -0.0989611768448433,
        -0.0529716355144438, -0.0980434501171241,  1.15107367264116);
    float3 v = mul(agx_inset, lin);
    v = clamp(log2(max(v, 1e-10)), -12.47393, 4.026069);
    v = (v + 12.47393) / (4.026069 + 12.47393);
    v = odt_agx_sigmoid(v);
    v = mul(agx_outset, v);
    v = pow(saturate(v), 2.2);
    return odt_to_srgb(v);
}
// ACES Filmic RRT + ODT fit (Stephen Hill).
float3 odt_aces(float3 lin) {
    lin = odt_sanitize_linear(lin);
    const float3x3 aces_in = float3x3(
        0.59719, 0.35458, 0.04823,
        0.07600, 0.90834, 0.01566,
        0.02840, 0.13383, 0.83777);
    const float3x3 aces_out = float3x3(
         1.60475, -0.53108, -0.07367,
        -0.10208,  1.10813, -0.00605,
        -0.00327, -0.07276,  1.07602);
    float3 v = mul(aces_in, lin);
    float3 a = v * (v + 0.0245786) - 0.000090537;
    float3 b = v * (0.983729 * v + 0.4329510) + 0.238081;
    v = mul(aces_out, a / max(b, 1e-5));
    return odt_to_srgb(v);
}
float3 odt_shape_for_lut(float3 lin, float shaper_mode) {
    lin = odt_sanitize_linear(lin);
    if (shaper_mode > 1.5) {
        // ACEScct shaper (linear toe below 0.0078125, log2 above).
        float3 lo = 10.5402377416545 * lin + 0.0729055341958355;
        float3 hi = (log2(max(lin, 1e-10)) + 9.72) / 17.52;
        return saturate(lin <= 0.0078125 ? lo : hi);
    }
    if (shaper_mode > 0.5) {
        // AgX Log shaper [-12.47393 .. +4.026069] -> [0, 1].
        return saturate((log2(max(lin, 1e-10)) + 12.47393) / 16.5);
    }
    return odt_deadlock(lin);
}
float3 odt_apply(float3 lin, float odt_mode) {
    if (odt_mode > 1.5 && odt_mode < 2.5)
        return odt_aces(lin);
    if (odt_mode > 0.5 && odt_mode < 1.5)
        return odt_agx(lin);
    return odt_deadlock(lin);
}
)";

}  // namespace odt_hlsl
