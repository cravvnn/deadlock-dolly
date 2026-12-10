#pragma once
// The editor's Post-FX block (DLYPFX01): the shot's LUT, film halation,
// anamorphic flare and lens dirt, lens warp, grain and vignette.
//
// dolly/post_fx.py mirrors this layout (WIRE, WIRE_OFFSET) and the ranges
// (RANGES); tests assert the two stay in step. Do not wrap this header in a
// namespace named `dolly` (see AGENTS.md rule 1).
//
// Layout, Python struct "<8s5I15f64s" (152 bytes), seqlocked like every block:
//     0  magic[8]    "DLYPFX01"
//     8  sequence    odd while writing, even when stable
//    12  abi         kWireAbi (1)
//    16  flags       bit0 LUT, bit1 halation, bit2 flare, bit3 grain,
//                    bit4 vignette, bit5 warp auto-zoom, bit6 warp hold
//                    (a layered export is recording)
//    20  warp        0 off, 1 fisheye, 2 panini
//    24  preset      0..4 built-in, 5 custom (lut_file)
//    28  values[15]  in kParam order (kRanges)
//    88  lut_file    UTF-8 basename, NUL padded (custom only)
//
// Offset: the unused tail of the 8 KiB Anim waveform page. DLYWAV01 takes the
// first 4,120 bytes (kEditorAnimWaveOffset .. +4120); DLYPFX01 sits at +4352
// (2,273,536 .. 2,273,688), well before the Collab page at 2,277,376, so the
// mapping size does not change.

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

// Effect switches in flag-bit and SetPostFxToggle order.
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
// Not a drawer switch: the editor sets it while a layered export or a still
// (Color plus layers or depth) records, so the warp never misaligns the layers.
constexpr std::uint32_t kFlagWarpHold = 1u << 6;
constexpr std::uint32_t kFlagMask = ((1u << kToggleCount) - 1u) | kFlagWarpHold;

enum WarpMode : std::uint32_t { kWarpOff = 0, kWarpFisheye = 1, kWarpPanini = 2 };
constexpr std::uint32_t kWarpModeCount = 3;
constexpr std::uint32_t kPresetSlots = 6; // 0..4 built-in, 5 custom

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
constexpr std::uint32_t kDefaultPreset = 1; // Print Film Warm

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
    // Whether any visible effect is on (auto-zoom alone draws nothing).
    bool any_active() const noexcept {
        return (flags & (kFlagLut | kFlagHalation | kFlagFlare | kFlagGrain | kFlagVignette)) != 0 ||
               warp != kWarpOff;
    }
    // Stages A..C (bright pass, bloom, streak) are needed only for these.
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

// Drawer action payloads (EditorAction SetPostFxToggle .. ResetPostFx).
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

} // namespace post_fx
