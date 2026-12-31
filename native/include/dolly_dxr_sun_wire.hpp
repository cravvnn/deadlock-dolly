#pragma once
// C8-3 Opt-In DXR 1.1 Differential Sun Visibility & Adjustable Sun Shadows (DLYDXR01, Action 287).
// Placed in the unused tail of the DLYCON01 page strictly after DLYUNHD1 (0 B SHM growth).

#include "dolly_cvar_unhide_wire.hpp"
#include "dolly_protocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dolly::dxr_sun_wire {

inline constexpr char kMagic[8] = {'D', 'L', 'Y', 'D', 'X', 'R', '0', '1'};
inline constexpr std::uint32_t kAbi = 1;
inline constexpr std::size_t kOffset = kEditorStageConstraintsOffset + 14848;

// Behavioral flags.
inline constexpr std::uint32_t kFlagEnabled = 1u << 0;
inline constexpr std::uint32_t kFlagPreferDxr11 = 1u << 1;
inline constexpr std::uint32_t kFlagAffectHeroes = 1u << 2;
inline constexpr std::uint32_t kFlagSoftPenumbra = 1u << 3;
inline constexpr std::uint32_t kFlagDebugMask = 1u << 4;
inline constexpr std::uint32_t kFlagMask =
    kFlagEnabled | kFlagPreferDxr11 | kFlagAffectHeroes | kFlagSoftPenumbra | kFlagDebugMask;

// Lighting presets.
inline constexpr std::uint32_t kPresetCustom = 0;
inline constexpr std::uint32_t kPresetGolden = 1;
inline constexpr std::uint32_t kPresetNoon = 2;
inline constexpr std::uint32_t kPresetDusk = 3;
inline constexpr std::uint32_t kPresetLowDrama = 4;
inline constexpr std::uint32_t kPresetCount = 5;

// EditorAction 287 op codes passed in action value.
inline constexpr std::uint32_t kOpSetEnabled = 0;
inline constexpr std::uint32_t kOpSetPreset = 1;
inline constexpr std::uint32_t kOpSetAngles = 2;
inline constexpr std::uint32_t kOpSetLook = 3;
inline constexpr std::uint32_t kOpSetSunColor = 4;
inline constexpr std::uint32_t kOpSetShadowTint = 5;
inline constexpr std::uint32_t kOpSetFlags = 6;
inline constexpr std::uint32_t kOpReset = 7;
inline constexpr std::uint32_t kOpCount = 8;

// Parameter bounds.
inline constexpr float kAzimuthMin = 0.0f;
inline constexpr float kAzimuthMax = 360.0f;
inline constexpr float kElevationMin = 5.0f;
inline constexpr float kElevationMax = 85.0f;
inline constexpr float kSoftnessMin = 0.25f;
inline constexpr float kSoftnessMax = 10.0f;
inline constexpr float kShadowDarknessMin = 0.0f;
inline constexpr float kShadowDarknessMax = 1.0f;
inline constexpr float kSunIntensityMin = 0.0f;
inline constexpr float kSunIntensityMax = 3.0f;
inline constexpr float kBounceLiftMin = 0.0f;
inline constexpr float kBounceLiftMax = 1.0f;
inline constexpr float kRayDistanceMin = 128.0f;
inline constexpr float kRayDistanceMax = 16384.0f;
inline constexpr float kContactThicknessMin = 4.0f;
inline constexpr float kContactThicknessMax = 128.0f;
inline constexpr float kBiasMin = 0.5f;
inline constexpr float kBiasMax = 32.0f;

#pragma pack(push, 1)
struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t preset;
    float azimuth_deg;
    float elevation_deg;
    float softness_deg;
    float shadow_darkness;
    float sun_intensity;
    float sun_color_rgb[3];
    float shadow_tint_rgb[3];
    float bounce_lift;
    float ray_distance;
    float contact_thickness;
    float bias;
    std::uint32_t reserved[11];
};
#pragma pack(pop)

static_assert(sizeof(Wire) == 128, "DLYDXR01 wire block must be 128 bytes");
static_assert(offsetof(Wire, sequence) == 8, "Seqlocked DLYDXR01 sequence offset");
static_assert(kOffset == 2329088, "DLYDXR01 offset");
static_assert(kOffset >= cvar_unhide_wire::kStatusOffset + sizeof(cvar_unhide_wire::Status),
              "DLYDXR01 sits strictly after DLYUNHD1");
static_assert(kOffset + sizeof(Wire) <=
                  kEditorStageConstraintsOffset + kEditorStageConstraintsPageBytes,
              "DLYDXR01 fits inside DLYCON01 page tail with 0 B SHM growth");

struct Config {
    std::uint32_t sequence = 0;
    std::uint32_t flags = kFlagPreferDxr11 | kFlagAffectHeroes | kFlagSoftPenumbra;
    std::uint32_t preset = kPresetGolden;
    float azimuth_deg = 42.0f;
    float elevation_deg = 22.0f;
    float softness_deg = 1.6f;
    float shadow_darkness = 0.65f;
    float sun_intensity = 1.25f;
    float sun_color_rgb[3] = {1.00f, 0.84f, 0.62f};
    float shadow_tint_rgb[3] = {0.26f, 0.34f, 0.52f};
    float bounce_lift = 0.20f;
    float ray_distance = 4096.0f;
    float contact_thickness = 28.0f;
    float bias = 2.0f;

    bool enabled() const noexcept { return (flags & kFlagEnabled) != 0; }
    bool prefer_dxr11() const noexcept { return (flags & kFlagPreferDxr11) != 0; }
    bool affect_heroes() const noexcept { return (flags & kFlagAffectHeroes) != 0; }
    bool soft_penumbra() const noexcept { return (flags & kFlagSoftPenumbra) != 0; }
    bool debug_mask() const noexcept { return (flags & kFlagDebugMask) != 0; }
};

inline Config preset_config(std::uint32_t preset, bool enabled = true) noexcept {
    Config c{};
    c.flags = (enabled ? kFlagEnabled : 0u) | kFlagPreferDxr11 | kFlagAffectHeroes |
              kFlagSoftPenumbra;
    c.preset = preset < kPresetCount ? preset : kPresetCustom;
    if (c.preset == kPresetGolden) {
        c.azimuth_deg = 38.0f;
        c.elevation_deg = 16.0f;
        c.softness_deg = 2.2f;
        c.shadow_darkness = 0.72f;
        c.sun_intensity = 1.55f;
        c.sun_color_rgb[0] = 1.00f;
        c.sun_color_rgb[1] = 0.76f;
        c.sun_color_rgb[2] = 0.44f;
        c.shadow_tint_rgb[0] = 0.22f;
        c.shadow_tint_rgb[1] = 0.30f;
        c.shadow_tint_rgb[2] = 0.52f;
        c.bounce_lift = 0.22f;
    } else if (c.preset == kPresetNoon) {
        c.azimuth_deg = 125.0f;
        c.elevation_deg = 74.0f;
        c.softness_deg = 0.85f;
        c.shadow_darkness = 0.58f;
        c.sun_intensity = 1.35f;
        c.sun_color_rgb[0] = 1.00f;
        c.sun_color_rgb[1] = 0.98f;
        c.sun_color_rgb[2] = 0.94f;
        c.shadow_tint_rgb[0] = 0.34f;
        c.shadow_tint_rgb[1] = 0.42f;
        c.shadow_tint_rgb[2] = 0.56f;
        c.bounce_lift = 0.30f;
    } else if (c.preset == kPresetDusk) {
        c.azimuth_deg = 250.0f;
        c.elevation_deg = 11.0f;
        c.softness_deg = 3.2f;
        c.shadow_darkness = 0.78f;
        c.sun_intensity = 1.15f;
        c.sun_color_rgb[0] = 1.00f;
        c.sun_color_rgb[1] = 0.52f;
        c.sun_color_rgb[2] = 0.38f;
        c.shadow_tint_rgb[0] = 0.18f;
        c.shadow_tint_rgb[1] = 0.22f;
        c.shadow_tint_rgb[2] = 0.46f;
        c.bounce_lift = 0.16f;
    } else if (c.preset == kPresetLowDrama) {
        c.azimuth_deg = 18.0f;
        c.elevation_deg = 9.0f;
        c.softness_deg = 1.1f;
        c.shadow_darkness = 0.88f;
        c.sun_intensity = 1.90f;
        c.sun_color_rgb[0] = 1.00f;
        c.sun_color_rgb[1] = 0.82f;
        c.sun_color_rgb[2] = 0.58f;
        c.shadow_tint_rgb[0] = 0.14f;
        c.shadow_tint_rgb[1] = 0.18f;
        c.shadow_tint_rgb[2] = 0.30f;
        c.bounce_lift = 0.10f;
    }
    return c;
}

// Source 2 Z-up unit direction pointing toward the sun.
inline void sun_direction_from_angles(float azimuth_deg, float elevation_deg,
                                      float out_dir[3]) noexcept {
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float az = azimuth_deg * kDegToRad;
    const float el = std::clamp(elevation_deg, kElevationMin, kElevationMax) * kDegToRad;
    const float ce = std::cos(el);
    out_dir[0] = ce * std::cos(az);
    out_dir[1] = ce * std::sin(az);
    out_dir[2] = std::sin(el);
}

inline bool finite_in(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

inline bool decode(const Wire& w, Config& out) noexcept {
    if (std::memcmp(w.magic, kMagic, sizeof(kMagic)) != 0 || w.abi != kAbi ||
        (w.sequence & 1u) != 0 || (w.flags & ~kFlagMask) != 0 || w.preset >= kPresetCount)
        return false;
    for (std::uint32_t r : w.reserved)
        if (r != 0)
            return false;
    if (!finite_in(w.azimuth_deg, kAzimuthMin, kAzimuthMax) ||
        !finite_in(w.elevation_deg, kElevationMin, kElevationMax) ||
        !finite_in(w.softness_deg, kSoftnessMin, kSoftnessMax) ||
        !finite_in(w.shadow_darkness, kShadowDarknessMin, kShadowDarknessMax) ||
        !finite_in(w.sun_intensity, kSunIntensityMin, kSunIntensityMax) ||
        !finite_in(w.bounce_lift, kBounceLiftMin, kBounceLiftMax) ||
        !finite_in(w.ray_distance, kRayDistanceMin, kRayDistanceMax) ||
        !finite_in(w.contact_thickness, kContactThicknessMin, kContactThicknessMax) ||
        !finite_in(w.bias, kBiasMin, kBiasMax))
        return false;
    for (int i = 0; i < 3; ++i) {
        if (!finite_in(w.sun_color_rgb[i], 0.0f, 1.0f) ||
            !finite_in(w.shadow_tint_rgb[i], 0.0f, 1.0f))
            return false;
    }

    Config c{};
    c.sequence = w.sequence;
    c.flags = w.flags;
    c.preset = w.preset;
    c.azimuth_deg = w.azimuth_deg;
    c.elevation_deg = w.elevation_deg;
    c.softness_deg = w.softness_deg;
    c.shadow_darkness = w.shadow_darkness;
    c.sun_intensity = w.sun_intensity;
    for (int i = 0; i < 3; ++i) {
        c.sun_color_rgb[i] = w.sun_color_rgb[i];
        c.shadow_tint_rgb[i] = w.shadow_tint_rgb[i];
    }
    c.bounce_lift = w.bounce_lift;
    c.ray_distance = w.ray_distance;
    c.contact_thickness = w.contact_thickness;
    c.bias = w.bias;
    out = c;
    return true;
}

inline Wire encode(const Config& c, std::uint32_t sequence = 0) noexcept {
    Wire w{};
    std::memcpy(w.magic, kMagic, sizeof(kMagic));
    w.sequence = sequence & ~1u;
    w.abi = kAbi;
    w.flags = c.flags & kFlagMask;
    w.preset = c.preset < kPresetCount ? c.preset : kPresetCustom;
    w.azimuth_deg = std::clamp(c.azimuth_deg, kAzimuthMin, kAzimuthMax);
    w.elevation_deg = std::clamp(c.elevation_deg, kElevationMin, kElevationMax);
    w.softness_deg = std::clamp(c.softness_deg, kSoftnessMin, kSoftnessMax);
    w.shadow_darkness = std::clamp(c.shadow_darkness, kShadowDarknessMin, kShadowDarknessMax);
    w.sun_intensity = std::clamp(c.sun_intensity, kSunIntensityMin, kSunIntensityMax);
    for (int i = 0; i < 3; ++i) {
        w.sun_color_rgb[i] = std::clamp(c.sun_color_rgb[i], 0.0f, 1.0f);
        w.shadow_tint_rgb[i] = std::clamp(c.shadow_tint_rgb[i], 0.0f, 1.0f);
    }
    w.bounce_lift = std::clamp(c.bounce_lift, kBounceLiftMin, kBounceLiftMax);
    w.ray_distance = std::clamp(c.ray_distance, kRayDistanceMin, kRayDistanceMax);
    w.contact_thickness = std::clamp(c.contact_thickness, kContactThicknessMin, kContactThicknessMax);
    w.bias = std::clamp(c.bias, kBiasMin, kBiasMax);
    return w;
}

}  // namespace dolly::dxr_sun_wire
