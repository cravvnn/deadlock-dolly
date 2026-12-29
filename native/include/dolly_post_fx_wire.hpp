#pragma once
// The editor's Post-FX block (DLYPFX01): the shot's LUT, film halation,
// anamorphic flare and lens dirt, lens warp, grain and vignette.
//
// dolly/post_fx.py mirrors this layout (WIRE, WIRE_OFFSET) and the ranges
// (RANGES); tests assert the two stay in step. Do not wrap this header in a
// namespace named `dolly`.
//
// Layout, Python struct "<8s5I15f64s" (152 bytes), seqlocked like every block:
//     0  magic[8]    "DLYPFX01"
//     8  sequence    odd while writing, even when stable
//    12  abi         kWireAbi (1)
//    16  flags       bit0 LUT, bit1 halation, bit2 flare, bit3 grain,
//                    bit4 vignette, bit5 warp auto-zoom, bit6 warp hold
//                    (a layered export is recording)
//    20  warp        0 off, 1 fisheye, 2 panini, 3 equisolid
//    24  preset      0..4 built-in, 5 custom (lut_file)
//    28  values[15]  in kParam order (kRanges)
//    88  lut_file    UTF-8 basename, NUL padded (custom only)
//
// Offset: the unused tail of the 8 KiB Anim waveform page. DLYWAV01 takes the
// first 4,120 bytes (kEditorAnimWaveOffset .. +4120); DLYPFX01 sits at +4352
// (2,273,536 .. 2,273,688), well before the Collab page at 2,277,376, so the
// mapping size does not change.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

#include "dolly_protocol.hpp"

namespace post_fx {

constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'P', 'F', 'X', '0', '1'};
constexpr std::uint32_t kWireAbi = 1;
constexpr std::size_t kWireOffset = dolly::kEditorAnimWaveOffset + 4352;
constexpr std::size_t kAnimWaveBlockBytes = 4120; // sizeof(EditorAnimWaveConfig)

enum Toggle : unsigned {
    kToggleLut = 0,
    kToggleHalation = 1,
    kToggleFlare = 2,
    kToggleGrain = 3,
    kToggleVignette = 4,
    kToggleWarpAutoZoom = 5,
    kToggleCount = 6,
};
constexpr std::uint32_t kFlagLut = 1u << kToggleLut;
constexpr std::uint32_t kFlagHalation = 1u << kToggleHalation;
constexpr std::uint32_t kFlagFlare = 1u << kToggleFlare;
constexpr std::uint32_t kFlagGrain = 1u << kToggleGrain;
constexpr std::uint32_t kFlagVignette = 1u << kToggleVignette;
constexpr std::uint32_t kFlagWarpAutoZoom = 1u << kToggleWarpAutoZoom;
constexpr std::uint32_t kFlagWarpHold = 1u << 6;
constexpr std::uint32_t kFlagMask = ((1u << kToggleCount) - 1u) | kFlagWarpHold;

enum WarpMode : std::uint32_t {
    kWarpOff = 0,
    kWarpFisheye = 1,
    kWarpPanini = 2,
    kWarpEquisolid = 3,
};
constexpr std::uint32_t kWarpModeCount = 4;
constexpr std::uint32_t kPresetSlots = 6;

// Scalar controls in wire and SetPostFxScalar order.
enum Param : unsigned {
    kLutIntensity = 0,
    kHalationAmount,
    kHalationSpread,
    kHalationThreshold,
    kHalationTint,
    kFlareIntensity,
    kFlareLength,
    kFlareThreshold,
    kFlareTint,
    kDirtAmount,
    kWarpStrength,
    kGrainAmount,
    kGrainSize,
    kVignetteAmount,
    kVignetteSoftness,
    kParamCount,
};

struct Range {
    float low, high;
};
constexpr Range kRanges[kParamCount] = {
    {0.0f, 1.0f},   // lut_intensity
    {0.0f, 1.0f},   // halation_amount
    {0.5f, 2.0f},   // halation_spread
    {0.2f, 0.95f},  // halation_threshold
    {0.0f, 1.0f},   // halation_tint (red .. amber)
    {0.0f, 1.0f},   // flare_intensity
    {0.25f, 2.0f},  // flare_length
    {0.5f, 0.98f},  // flare_threshold
    {0.0f, 1.0f},   // flare_tint (cyan .. gold)
    {0.0f, 1.0f},   // dirt_amount
    {0.0f, 1.0f},   // warp_strength
    {0.0f, 1.0f},   // grain_amount
    {0.5f, 3.0f},   // grain_size
    {0.0f, 1.0f},   // vignette_amount
    {0.2f, 1.0f},   // vignette_softness
};
constexpr float kDefaults[kParamCount] = {0.85f, 0.5f, 1.0f, 0.5f, 0.5f,  0.5f, 1.0f, 0.86f,
                                          0.0f,  0.4f, 0.7f, 0.4f, 1.0f, 0.4f, 0.65f};
constexpr std::uint32_t kDefaultPreset = 1;

#pragma pack(push, 1)
struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t warp;
    std::uint32_t preset;
    float values[kParamCount];
    char lut_file[64];
};
#pragma pack(pop)
static_assert(sizeof(Wire) == 152, "Python <8s5I15f64s Post-FX wire layout must match");
static_assert(offsetof(Wire, sequence) == 8, "Seqlocked block layout");
static_assert(offsetof(Wire, values) == 28 && offsetof(Wire, lut_file) == 88,
              "Python Post-FX wire field offsets must match");
static_assert(kWireOffset == 2273536, "DLYPFX01 offset matches dolly/post_fx.py WIRE_OFFSET");
static_assert(kWireOffset >= dolly::kEditorAnimWaveOffset + kAnimWaveBlockBytes,
              "DLYPFX01 follows DLYWAV01 in the Anim waveform page");
static_assert(kWireOffset + sizeof(Wire) <=
                  dolly::kEditorAnimWaveOffset + dolly::kEditorAnimWavePageBytes,
              "DLYPFX01 fits the Anim waveform page's tail");
static_assert(kWireOffset + sizeof(Wire) <= dolly::kEditorCollabOffset &&
                  kWireOffset + sizeof(Wire) <= dolly::kMappingBytes,
              "DLYPFX01 ends before the Collab page");

struct Settings {
    std::uint32_t flags = kFlagWarpAutoZoom;
    std::uint32_t warp = kWarpOff;
    std::uint32_t preset = kDefaultPreset;
    float values[kParamCount]{};
    char lut_file[64]{};

    Settings() noexcept {
        std::memcpy(values, kDefaults, sizeof(values));
    }
    bool on(Toggle t) const noexcept {
        return (flags & (1u << t)) != 0;
    }
    float value(Param p) const noexcept {
        return values[p];
    }
    bool any_active() const noexcept {
        return (flags & (kFlagLut | kFlagHalation | kFlagFlare | kFlagGrain | kFlagVignette)) != 0 ||
               warp != kWarpOff;
    }
    bool needs_bloom() const noexcept {
        return (flags & (kFlagHalation | kFlagFlare)) != 0;
    }
};

inline bool in_range(float value, Range range) noexcept {
    return std::isfinite(value) && value >= range.low && value <= range.high;
}

inline float clamp_param(unsigned index, float value) noexcept {
    const Range r = kRanges[index];
    return value < r.low ? r.low : (value > r.high ? r.high : value);
}

// A lut_file field: NUL-terminated inside its 64 bytes, every byte after the
// terminator NUL.
inline bool terminated_name(const char (&name)[64]) noexcept {
    const void* nul = std::memchr(name, 0, sizeof(name));
    if (!nul)
        return false;
    const auto* p = static_cast<const char*>(nul);
    for (const char* q = p; q < name + sizeof(name); ++q)
        if (*q)
            return false;
    return true;
}

// Rejects the wrong magic or ABI, unknown flag bits, an unknown warp mode or
// preset, any non-finite value and an unterminated file name. Finite values
// outside their range are clamped. A zeroed block (nothing published) is
// rejected.
inline std::optional<Settings> decode(const Wire& wire) noexcept {
    if (std::memcmp(wire.magic, kWireMagic, sizeof(wire.magic)) != 0 || wire.abi != kWireAbi ||
        (wire.flags & ~kFlagMask) != 0 || wire.warp >= kWarpModeCount ||
        wire.preset >= kPresetSlots || !terminated_name(wire.lut_file))
        return std::nullopt;
    Settings s;
    s.flags = wire.flags;
    s.warp = wire.warp;
    s.preset = wire.preset;
    for (unsigned i = 0; i < kParamCount; ++i) {
        if (!std::isfinite(wire.values[i]))
            return std::nullopt;
        s.values[i] = clamp_param(i, wire.values[i]);
    }
    std::memcpy(s.lut_file, wire.lut_file, sizeof(s.lut_file));
    return s;
}

inline Wire encode(const Settings& s, std::uint32_t sequence = 0) noexcept {
    Wire w{};
    std::memcpy(w.magic, kWireMagic, sizeof(w.magic));
    w.sequence = sequence;
    w.abi = kWireAbi;
    w.flags = s.flags & kFlagMask;
    w.warp = s.warp < kWarpModeCount ? s.warp : kWarpOff;
    w.preset = s.preset < kPresetSlots ? s.preset : kDefaultPreset;
    for (unsigned i = 0; i < kParamCount; ++i)
        w.values[i] = std::isfinite(s.values[i]) ? clamp_param(i, s.values[i]) : kDefaults[i];
    const void* nul = std::memchr(s.lut_file, 0, sizeof(s.lut_file));
    const std::size_t n = nul ? std::size_t(static_cast<const char*>(nul) - s.lut_file)
                              : sizeof(s.lut_file) - 1;
    std::memcpy(w.lut_file, s.lut_file, n);
    return w;
}

inline bool valid_toggle(double index, double on) noexcept {
    return std::isfinite(index) && index == std::floor(index) && index >= 0 &&
           index < kToggleCount && (on == 0.0 || on == 1.0);
}
inline bool valid_scalar(double index, double value) noexcept {
    if (!std::isfinite(index) || index != std::floor(index) || index < 0 || index >= kParamCount ||
        !std::isfinite(value))
        return false;
    const Range r = kRanges[unsigned(index)];
    return value >= r.low - 1e-6 && value <= r.high + 1e-6;
}
inline bool valid_warp_mode(double value) noexcept {
    return std::isfinite(value) && value == std::floor(value) && value >= 0 &&
           value < kWarpModeCount;
}
inline bool valid_preset(double value) noexcept {
    return std::isfinite(value) && value == std::floor(value) && value >= 0 &&
           value < kPresetSlots;
}

// DLYPFX03: additive Post-FX Optics block (Moustache Brown-Conrady k1/k2 warp,
// glass-edge lateral CA / corner softness / barrel rim / chromatic ring, and
// high-res still warp toggle). Placed in the unused tail of the DLYCON01 page
// (2,314,240 + 13,088 = 2,327,328 .. 2,327,456) so kMappingBytes does not grow.
// Mirrored by dolly/post_fx.py (OPTICS_WIRE, OPTICS_WIRE_OFFSET).
constexpr char kOpticsMagic[8] = {'D', 'L', 'Y', 'P', 'F', 'X', '0', '3'};
constexpr std::uint32_t kOpticsAbi = 1;
constexpr std::size_t kOpticsOffset = dolly::kEditorStageConstraintsOffset + 13088;

constexpr std::uint32_t kOpticsFlagMoustache = 1u << 0;
constexpr std::uint32_t kOpticsFlagGlassEdge = 1u << 1;
constexpr std::uint32_t kOpticsFlagStillWarp = 1u << 2;
constexpr std::uint32_t kOpticsFlagMask = 0x7u;

constexpr float kOpticsK1Min = -0.35f, kOpticsK1Max = 0.35f;
constexpr float kOpticsK2Min = -0.25f, kOpticsK2Max = 0.25f;

#pragma pack(push, 1)
struct OpticsWire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t reserved;
    float k1;
    float k2;
    float edge_ca;
    float edge_softness;
    float glass_rim;
    float barrel_ring;
    float pad[20];
};
#pragma pack(pop)
static_assert(sizeof(OpticsWire) == 128, "Python <8s4I26f DLYPFX03 layout must match");
static_assert(offsetof(OpticsWire, sequence) == 8, "Seqlocked DLYPFX03 layout");
static_assert(kOpticsOffset == 2327328, "DLYPFX03 offset matches dolly/post_fx.py");
static_assert(kOpticsOffset + sizeof(OpticsWire) <= dolly::kMappingBytes,
              "DLYPFX03 fits DLYCON01 tail");

struct OpticsSettings {
    std::uint32_t flags = kOpticsFlagStillWarp;
    float k1 = 0.0f;
    float k2 = 0.0f;
    float edge_ca = 0.0f;
    float edge_softness = 0.0f;
    float glass_rim = 0.0f;
    float barrel_ring = 0.0f;

    bool moustache() const noexcept { return (flags & kOpticsFlagMoustache) != 0; }
    bool glass_edge() const noexcept { return (flags & kOpticsFlagGlassEdge) != 0; }
    bool still_warp() const noexcept { return (flags & kOpticsFlagStillWarp) != 0; }
    bool moustache_active() const noexcept {
        return moustache() && (std::fabs(k1) > 1e-5f || std::fabs(k2) > 1e-5f);
    }
    bool glass_active() const noexcept {
        return glass_edge() &&
               (edge_ca > 1e-5f || edge_softness > 1e-5f || glass_rim > 1e-5f ||
                barrel_ring > 1e-5f);
    }
    bool any_active() const noexcept { return moustache_active() || glass_active(); }
};

inline float clamp_f(float v, float lo, float hi) noexcept {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline std::optional<OpticsSettings> decode_optics(const OpticsWire& w) noexcept {
    if (std::memcmp(w.magic, kOpticsMagic, sizeof(w.magic)) != 0 || w.abi != kOpticsAbi ||
        (w.flags & ~kOpticsFlagMask) != 0 || w.reserved != 0)
        return std::nullopt;
    const float fields[6] = {w.k1, w.k2, w.edge_ca, w.edge_softness, w.glass_rim, w.barrel_ring};
    for (float v : fields)
        if (!std::isfinite(v))
            return std::nullopt;
    for (float p : w.pad)
        if (p != 0.0f)
            return std::nullopt;
    OpticsSettings s;
    s.flags = w.flags;
    s.k1 = clamp_f(w.k1, kOpticsK1Min, kOpticsK1Max);
    s.k2 = clamp_f(w.k2, kOpticsK2Min, kOpticsK2Max);
    s.edge_ca = clamp_f(w.edge_ca, 0.0f, 1.0f);
    s.edge_softness = clamp_f(w.edge_softness, 0.0f, 1.0f);
    s.glass_rim = clamp_f(w.glass_rim, 0.0f, 1.0f);
    s.barrel_ring = clamp_f(w.barrel_ring, 0.0f, 1.0f);
    return s;
}

inline OpticsWire encode_optics(const OpticsSettings& s, std::uint32_t sequence = 0) noexcept {
    OpticsWire w{};
    std::memcpy(w.magic, kOpticsMagic, sizeof(w.magic));
    w.sequence = sequence;
    w.abi = kOpticsAbi;
    w.flags = s.flags & kOpticsFlagMask;
    w.k1 = std::isfinite(s.k1) ? clamp_f(s.k1, kOpticsK1Min, kOpticsK1Max) : 0.0f;
    w.k2 = std::isfinite(s.k2) ? clamp_f(s.k2, kOpticsK2Min, kOpticsK2Max) : 0.0f;
    w.edge_ca = std::isfinite(s.edge_ca) ? clamp_f(s.edge_ca, 0.0f, 1.0f) : 0.0f;
    w.edge_softness = std::isfinite(s.edge_softness) ? clamp_f(s.edge_softness, 0.0f, 1.0f) : 0.0f;
    w.glass_rim = std::isfinite(s.glass_rim) ? clamp_f(s.glass_rim, 0.0f, 1.0f) : 0.0f;
    w.barrel_ring = std::isfinite(s.barrel_ring) ? clamp_f(s.barrel_ring, 0.0f, 1.0f) : 0.0f;
    return w;
}

// Analytic zero-black-border zoom scale for Brown-Conrady moustache distortion:
// source_p = (p * z) * max(0.25, 1 + k1*r2 + k2*r2^2) where r2 = |p*z*(aspect,1)|^2 / (aspect^2+1).
// Finds largest z in [0.35, 1.0] so all boundary samples stay within [-1, 1]^2.
inline float compute_moustache_auto_zoom(float k1, float k2, float aspect, bool auto_zoom) noexcept {
    if (!auto_zoom || !std::isfinite(aspect) || aspect < 0.25f)
        return 1.0f;
    const float inv_r2_max = 1.0f / (aspect * aspect + 1.0f);
    auto max_extent = [&](float z) noexcept -> float {
        float m = 0.0f;
        // Check top/bottom edges (|py|=1, px in [0..1]) and left/right edges (|px|=1, py in [0..1]).
        for (int i = 0; i <= 16; ++i) {
            const float t = float(i) / 16.0f;
            {
                const float px = t * z, py = z;
                const float r2 = (px * px * aspect * aspect + py * py) * inv_r2_max;
                const float s = (std::max)(0.25f, 1.0f + k1 * r2 + k2 * r2 * r2);
                m = (std::max)(m, (std::max)(px * s, py * s));
            }
            {
                const float px = z, py = t * z;
                const float r2 = (px * px * aspect * aspect + py * py) * inv_r2_max;
                const float s = (std::max)(0.25f, 1.0f + k1 * r2 + k2 * r2 * r2);
                m = (std::max)(m, (std::max)(px * s, py * s));
            }
        }
        return m;
    };
    if (max_extent(1.0f) <= 1.0f)
        return 1.0f;
    float lo = 0.35f, hi = 1.0f;
    for (int iter = 0; iter < 18; ++iter) {
        const float mid = 0.5f * (lo + hi);
        if (max_extent(mid) <= 1.0f)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

}
