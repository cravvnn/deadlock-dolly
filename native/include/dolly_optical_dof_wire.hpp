#pragma once
// Optical DOF (W3-2: Pre-Tonemap 5-Stage "True Lens Fill" Optical DOF) wire contract.
//
// Seqlocked 96-byte block DLYODOF1 placed in the additive DLYCON01 16 KiB tail
// immediately after DLYPFX03 (offset 2,327,456). Legacy DLYDOF01 remains untouched
// at its original offset.
//
// Deliberately outside `namespace dolly` to avoid bridge_win.cpp anonymous
// namespace ambiguity under MSVC.

#include "dolly_post_fx_wire.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

namespace optical_dof {

inline constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'O', 'D', 'O', 'F', '1'};
inline constexpr std::uint32_t kWireAbi = 1;
inline constexpr std::size_t kWireOffset = ::post_fx::kOpticsOffset + sizeof(::post_fx::OpticsWire);

inline constexpr std::uint32_t kFlagEnabled = 1u << 0;
inline constexpr std::uint32_t kFlagRackLink = 1u << 1;
inline constexpr std::uint32_t kFlagCatseye = 1u << 2;
inline constexpr std::uint32_t kFlagAutoFocusLock = 1u << 3;
inline constexpr std::uint32_t kFlagMask = 0xFu;

inline constexpr std::uint32_t kQualityDraft = 0;
inline constexpr std::uint32_t kQualityBalanced = 1;
inline constexpr std::uint32_t kQualityCinema = 2;
inline constexpr std::uint32_t kQualityCount = 3;

inline constexpr float kMinFstop = 1.2f, kMaxFstop = 22.0f, kDefFstop = 2.8f;
inline constexpr float kMinFocalMm = 14.0f, kMaxFocalMm = 200.0f, kDefFocalMm = 50.0f;
inline constexpr float kMinFocusDist = 10.0f, kMaxFocusDist = 5000.0f, kDefFocusDist = 320.0f;
inline constexpr float kMinSensorMm = 12.0f, kMaxSensorMm = 70.0f, kDefSensorMm = 36.0f;
inline constexpr float kMinMaxCocPx = 2.0f, kMaxMaxCocPx = 64.0f, kDefMaxCocPx = 24.0f;
inline constexpr float kMinBladeRot = 0.0f, kMaxBladeRot = 360.0f, kDefBladeRot = 0.0f;
inline constexpr float kMinAnamorphic = 0.5f, kMaxAnamorphic = 2.0f, kDefAnamorphic = 1.0f;
inline constexpr float kMinCatseye = 0.0f, kMaxCatseye = 1.0f, kDefCatseye = 0.35f;
inline constexpr float kMinHighlightBoost = 0.0f, kMaxHighlightBoost = 4.0f, kDefHighlightBoost = 1.0f;
inline constexpr float kMinBokehThresh = 0.5f, kMaxBokehThresh = 10.0f, kDefBokehThresh = 1.5f;
inline constexpr float kMinBias = 0.0f, kMaxBias = 2.0f, kDefBias = 1.0f;
inline constexpr float kMinPullPush = 0.0f, kMaxPullPush = 1.0f, kDefPullPush = 0.85f;
inline constexpr std::uint32_t kDefBlades = 7;

#pragma pack(push, 1)
struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t blades;
    float aperture_fstop;
    float focal_length_mm;
    float focus_distance;
    float sensor_width_mm;
    float max_coc_px;
    float blade_rotation;
    float anamorphic_squeeze;
    float catseye_strength;
    float bokeh_highlight_boost;
    float bokeh_threshold;
    float near_bias;
    float far_bias;
    float pull_push_strength;
    float reserved_f0;
    float reserved_f1;
    std::uint32_t quality;
    std::uint32_t pad[2];
};
#pragma pack(pop)

static_assert(sizeof(Wire) == 96, "Python <8s4I15f3I Optical DOF wire layout must match");
static_assert(offsetof(Wire, sequence) == 8, "Seqlocked block layout");
static_assert(offsetof(Wire, aperture_fstop) == 24, "Optical DOF float offset must match");
static_assert(offsetof(Wire, quality) == 84, "Optical DOF quality offset must match");
static_assert(kWireOffset == 2327456, "DLYODOF1 offset matches dolly/optical_dof.py WIRE_OFFSET");
static_assert(kWireOffset + sizeof(Wire) <= dolly::kMappingBytes,
              "DLYODOF1 fits inside the DLYCON01 16 KiB tail");

struct Settings {
    std::uint32_t flags = kFlagRackLink | kFlagCatseye;
    std::uint32_t blades = kDefBlades;
    float aperture_fstop = kDefFstop;
    float focal_length_mm = kDefFocalMm;
    float focus_distance = kDefFocusDist;
    float sensor_width_mm = kDefSensorMm;
    float max_coc_px = kDefMaxCocPx;
    float blade_rotation = kDefBladeRot;
    float anamorphic_squeeze = kDefAnamorphic;
    float catseye_strength = kDefCatseye;
    float bokeh_highlight_boost = kDefHighlightBoost;
    float bokeh_threshold = kDefBokehThresh;
    float near_bias = kDefBias;
    float far_bias = kDefBias;
    float pull_push_strength = kDefPullPush;
    std::uint32_t quality = kQualityBalanced;

    bool enabled() const noexcept { return (flags & kFlagEnabled) != 0; }
    bool rack_link() const noexcept { return (flags & kFlagRackLink) != 0; }
    bool catseye_enabled() const noexcept { return (flags & kFlagCatseye) != 0; }
    bool autofocus_lock() const noexcept { return (flags & kFlagAutoFocusLock) != 0; }
};

inline float clamp_f(float v, float lo, float hi) noexcept {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline std::uint32_t clamp_blades(std::uint32_t b) noexcept {
    if (b == 0)
        return 0;
    if (b < 5)
        return 5;
    if (b > 9)
        return 9;
    return b;
}

inline std::optional<Settings> decode(const Wire& w) noexcept {
    if (std::memcmp(w.magic, kWireMagic, sizeof(w.magic)) != 0 || w.abi != kWireAbi ||
        (w.flags & ~kFlagMask) != 0 || w.quality >= kQualityCount)
        return std::nullopt;
    const float vals[] = {
        w.aperture_fstop, w.focal_length_mm, w.focus_distance, w.sensor_width_mm,
        w.max_coc_px, w.blade_rotation, w.anamorphic_squeeze, w.catseye_strength,
        w.bokeh_highlight_boost, w.bokeh_threshold, w.near_bias, w.far_bias,
        w.pull_push_strength,
    };
    for (float f : vals) {
        if (!std::isfinite(f))
            return std::nullopt;
    }
    Settings s;
    s.flags = w.flags & kFlagMask;
    s.blades = clamp_blades(w.blades);
    s.aperture_fstop = clamp_f(w.aperture_fstop, kMinFstop, kMaxFstop);
    s.focal_length_mm = clamp_f(w.focal_length_mm, kMinFocalMm, kMaxFocalMm);
    s.focus_distance = clamp_f(w.focus_distance, kMinFocusDist, kMaxFocusDist);
    s.sensor_width_mm = clamp_f(w.sensor_width_mm, kMinSensorMm, kMaxSensorMm);
    s.max_coc_px = clamp_f(w.max_coc_px, kMinMaxCocPx, kMaxMaxCocPx);
    s.blade_rotation = clamp_f(w.blade_rotation, kMinBladeRot, kMaxBladeRot);
    s.anamorphic_squeeze = clamp_f(w.anamorphic_squeeze, kMinAnamorphic, kMaxAnamorphic);
    s.catseye_strength = clamp_f(w.catseye_strength, kMinCatseye, kMaxCatseye);
    s.bokeh_highlight_boost = clamp_f(w.bokeh_highlight_boost, kMinHighlightBoost, kMaxHighlightBoost);
    s.bokeh_threshold = clamp_f(w.bokeh_threshold, kMinBokehThresh, kMaxBokehThresh);
    s.near_bias = clamp_f(w.near_bias, kMinBias, kMaxBias);
    s.far_bias = clamp_f(w.far_bias, kMinBias, kMaxBias);
    s.pull_push_strength = clamp_f(w.pull_push_strength, kMinPullPush, kMaxPullPush);
    s.quality = w.quality;
    return s;
}

}  // namespace optical_dof
