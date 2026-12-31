#pragma once
// C8-2: Per-Instance Native Actor Look & In-Game Shader Editor wire contract (DLYMAT01).
//
// Seqlocked wire block placed in the unused 8,192-byte tail of the DLYMSH01
// custom-mesh page (offset 2,342,912 + 24,576 = 2,367,488), requiring 0 bytes
// of shared-memory growth for DLYMAT01.
//
// dolly/actor_look_wire.py mirrors this layout byte-for-byte:
//   Header: <8s6I>     32 bytes  (magic[8], sequence, abi, count, flags, reserved[2])
//   Row:    <4I22f2I>  112 bytes x 64 slots = 7,168 bytes
//   Total:  7,200 bytes <= 8,192 bytes tail.

#include "dolly_custom_mesh_dx11.hpp"
#include "dolly_protocol.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dolly::actor_look_wire {

inline constexpr char kMagic[8] = {'D', 'L', 'Y', 'M', 'A', 'T', '0', '1'};
inline constexpr std::uint32_t kAbi = 1;
inline constexpr std::size_t kOffset = kEditorSceneCustomMeshOffset + 24576;
inline constexpr std::size_t kPageTailBytes = kEditorSceneCustomMeshPageBytes - 24576;
inline constexpr std::size_t kMaxSlots = 64;

static_assert(kOffset == 2367488, "DLYMAT01 offset matches Python OFFSET");
static_assert(kPageTailBytes == 8192, "DLYMSH01 page tail holds 8,192 bytes");

// Header flags (default 0 = active; bit 0 globally mutes all overrides without losing rows).
inline constexpr std::uint32_t kHeaderFlagMuted = 1u << 0;
inline constexpr std::uint32_t kHeaderFlagMask = kHeaderFlagMuted;

// Per-row look flags.
inline constexpr std::uint32_t kFlagEnabled = 1u << 0;
inline constexpr std::uint32_t kFlagUnlit = 1u << 1;
inline constexpr std::uint32_t kFlagOutline = 1u << 2;
inline constexpr std::uint32_t kFlagCel = 1u << 3;
inline constexpr std::uint32_t kFlagFresnelRim = 1u << 4;
inline constexpr std::uint32_t kFlagHologramScan = 1u << 5;
inline constexpr std::uint32_t kFlagMask = kFlagEnabled | kFlagUnlit | kFlagOutline | kFlagCel |
                                           kFlagFresnelRim | kFlagHologramScan;

// Built-in presets (0..7).
inline constexpr std::uint32_t kPresetDefault = 0;
inline constexpr std::uint32_t kPresetCelNpr = 1;
inline constexpr std::uint32_t kPresetChrome = 2;
inline constexpr std::uint32_t kPresetHologram = 3;
inline constexpr std::uint32_t kPresetMatteClay = 4;
inline constexpr std::uint32_t kPresetGoldStatue = 5;
inline constexpr std::uint32_t kPresetSilhouette = 6;
inline constexpr std::uint32_t kPresetRimLit = 7;
inline constexpr std::uint32_t kPresetCount = 8;

// Special UID values.
inline constexpr std::uint32_t kUidAllHeroes = 0;
inline constexpr std::uint32_t kUidReplayBit = 0x80000000u;
inline constexpr std::uint32_t kUidMasterSentinel = 0xFFFFFFFFu;

// EditorAction 285 (actor_look_action) op codes carried in EditorEvent::value:
//   pose[0] = target uid (0 = All Heroes, Stage uid, Replay 0x80000000 | entity_index,
//             or 0xFFFFFFFF sentinel for master toggle / clear-all)
//   kOpSetEnabled    (0): pose[1] = 0|1 (uid == 0xFFFFFFFF toggles master enabled)
//   kOpSetPreset     (1): pose[1] = preset id (0..7)
//   kOpSetTint       (2): pose[1..3] = rgb (0..1), pose[4] = strength (0..1)
//   kOpSetEmissive   (3): pose[1..3] = rgb (0..1), pose[4] = strength (0..4)
//   kOpSetRim        (4): pose[1..3] = rgb (0..1), pose[4] = strength (0..3), pose[5] = power (1..8)
//   kOpSetSurface    (5): pose[1] = roughness_bias (-1..1), pose[2] = metallic (0..1),
//                         pose[3] = outline_width (0..3), pose[4] = toon_bands (0 or 2..6)
//   kOpSetGrade      (6): pose[1] = exposure (-2..2), pose[2] = saturation (0..2),
//                         pose[3] = contrast (0.5..2)
//   kOpSetFlags      (7): pose[1] = row flags bitmask (kFlagMask)
//   kOpSetShadowTint (8): pose[1..3] = shadow_tint_rgb (0..1)
//   kOpReset         (9): pose[1] >= 0.5 or uid == 0xFFFFFFFF clears all; else removes uid row
inline constexpr std::uint32_t kActionId = 285;
inline constexpr std::uint32_t kOpSetEnabled = 0;
inline constexpr std::uint32_t kOpSetPreset = 1;
inline constexpr std::uint32_t kOpSetTint = 2;
inline constexpr std::uint32_t kOpSetEmissive = 3;
inline constexpr std::uint32_t kOpSetRim = 4;
inline constexpr std::uint32_t kOpSetSurface = 5;
inline constexpr std::uint32_t kOpSetGrade = 6;
inline constexpr std::uint32_t kOpSetFlags = 7;
inline constexpr std::uint32_t kOpSetShadowTint = 8;
inline constexpr std::uint32_t kOpReset = 9;
inline constexpr std::uint32_t kOpCount = 10;

#pragma pack(push, 1)
struct Header {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t count;
    std::uint32_t flags;
    std::uint32_t reserved[2];
};

struct Row {
    std::uint32_t uid;
    std::uint32_t flags;
    std::uint32_t preset;
    std::uint32_t toon_bands;
    float tint_rgb[3];
    float tint_strength;
    float emissive_rgb[3];
    float emissive_strength;
    float rim_rgb[3];
    float rim_strength;
    float rim_power;
    float roughness_bias;
    float metallic;
    float outline_width;
    float exposure;
    float saturation;
    float contrast;
    float shadow_tint_rgb[3];
    std::uint32_t reserved[2];
};

struct WireBlock {
    Header header;
    Row rows[kMaxSlots];
};
#pragma pack(pop)

static_assert(sizeof(Header) == 32, "DLYMAT01 header must be 32 bytes");
static_assert(offsetof(Header, sequence) == 8, "DLYMAT01 seqlock offset must be +8");
static_assert(sizeof(Row) == 112, "DLYMAT01 row must be 112 bytes");
static_assert(sizeof(WireBlock) == 7200, "DLYMAT01 block must be 7,200 bytes");
static_assert(sizeof(WireBlock) <= kPageTailBytes, "DLYMAT01 fits inside 8,192-byte tail");
static_assert(kOffset >= custom_mesh_wire::kOffset + sizeof(custom_mesh_wire::WireBlock),
              "DLYMAT01 must not overlap DLYMSH01 payload");
static_assert(kOffset + sizeof(WireBlock) <=
                  kEditorSceneCustomMeshOffset + kEditorSceneCustomMeshPageBytes,
              "DLYMAT01 fits inside DLYMSH01 32 KiB page");
static_assert(kOffset + sizeof(WireBlock) <= kMappingBytes,
              "DLYMAT01 fits inside kMappingBytes with zero SHM growth");

inline Row default_row(std::uint32_t uid = 0) noexcept {
    Row r{};
    r.uid = uid;
    r.flags = 0;
    r.preset = kPresetDefault;
    r.toon_bands = 0;
    r.tint_rgb[0] = 1.0f;
    r.tint_rgb[1] = 1.0f;
    r.tint_rgb[2] = 1.0f;
    r.tint_strength = 0.0f;
    r.emissive_rgb[0] = 1.0f;
    r.emissive_rgb[1] = 1.0f;
    r.emissive_rgb[2] = 1.0f;
    r.emissive_strength = 0.0f;
    r.rim_rgb[0] = 0.4f;
    r.rim_rgb[1] = 0.8f;
    r.rim_rgb[2] = 1.0f;
    r.rim_strength = 0.0f;
    r.rim_power = 3.0f;
    r.roughness_bias = 0.0f;
    r.metallic = 0.0f;
    r.outline_width = 0.0f;
    r.exposure = 0.0f;
    r.saturation = 1.0f;
    r.contrast = 1.0f;
    r.shadow_tint_rgb[0] = 0.18f;
    r.shadow_tint_rgb[1] = 0.20f;
    r.shadow_tint_rgb[2] = 0.32f;
    r.reserved[0] = 0;
    r.reserved[1] = 0;
    return r;
}

inline Row preset_row(std::uint32_t preset, std::uint32_t uid) noexcept {
    Row r = default_row(uid);
    switch (preset) {
    case kPresetCelNpr:
        r.preset = kPresetCelNpr;
        r.flags = kFlagEnabled | kFlagCel | kFlagOutline | kFlagFresnelRim;
        r.toon_bands = 3;
        r.tint_rgb[0] = 1.00f;
        r.tint_rgb[1] = 0.98f;
        r.tint_rgb[2] = 0.95f;
        r.tint_strength = 0.08f;
        r.rim_rgb[0] = 1.00f;
        r.rim_rgb[1] = 0.92f;
        r.rim_rgb[2] = 0.72f;
        r.rim_strength = 0.65f;
        r.rim_power = 3.5f;
        r.roughness_bias = 0.15f;
        r.metallic = 0.0f;
        r.outline_width = 2.0f;
        r.exposure = 0.12f;
        r.saturation = 1.28f;
        r.contrast = 1.15f;
        r.shadow_tint_rgb[0] = 0.14f;
        r.shadow_tint_rgb[1] = 0.16f;
        r.shadow_tint_rgb[2] = 0.34f;
        break;
    case kPresetChrome:
        r.preset = kPresetChrome;
        r.flags = kFlagEnabled | kFlagFresnelRim;
        r.tint_rgb[0] = 0.86f;
        r.tint_rgb[1] = 0.90f;
        r.tint_rgb[2] = 0.96f;
        r.tint_strength = 0.72f;
        r.rim_rgb[0] = 0.85f;
        r.rim_rgb[1] = 0.93f;
        r.rim_rgb[2] = 1.00f;
        r.rim_strength = 0.85f;
        r.rim_power = 2.8f;
        r.roughness_bias = -0.85f;
        r.metallic = 0.98f;
        r.exposure = 0.15f;
        r.saturation = 0.18f;
        r.contrast = 1.25f;
        r.shadow_tint_rgb[0] = 0.12f;
        r.shadow_tint_rgb[1] = 0.15f;
        r.shadow_tint_rgb[2] = 0.22f;
        break;
    case kPresetHologram:
        r.preset = kPresetHologram;
        r.flags = kFlagEnabled | kFlagFresnelRim | kFlagHologramScan;
        r.tint_rgb[0] = 0.12f;
        r.tint_rgb[1] = 0.82f;
        r.tint_rgb[2] = 1.00f;
        r.tint_strength = 0.85f;
        r.emissive_rgb[0] = 0.10f;
        r.emissive_rgb[1] = 0.88f;
        r.emissive_rgb[2] = 1.00f;
        r.emissive_strength = 0.65f;
        r.rim_rgb[0] = 0.35f;
        r.rim_rgb[1] = 0.96f;
        r.rim_rgb[2] = 1.00f;
        r.rim_strength = 2.10f;
        r.rim_power = 2.2f;
        r.roughness_bias = -0.25f;
        r.metallic = 0.15f;
        r.exposure = 0.20f;
        r.saturation = 1.30f;
        r.contrast = 1.10f;
        r.shadow_tint_rgb[0] = 0.04f;
        r.shadow_tint_rgb[1] = 0.22f;
        r.shadow_tint_rgb[2] = 0.36f;
        break;
    case kPresetMatteClay:
        r.preset = kPresetMatteClay;
        r.flags = kFlagEnabled;
        r.tint_rgb[0] = 0.82f;
        r.tint_rgb[1] = 0.75f;
        r.tint_rgb[2] = 0.68f;
        r.tint_strength = 0.82f;
        r.rim_rgb[0] = 0.95f;
        r.rim_rgb[1] = 0.88f;
        r.rim_rgb[2] = 0.80f;
        r.rim_strength = 0.0f;
        r.rim_power = 3.0f;
        r.roughness_bias = 0.95f;
        r.metallic = 0.0f;
        r.exposure = 0.05f;
        r.saturation = 0.22f;
        r.contrast = 0.92f;
        r.shadow_tint_rgb[0] = 0.26f;
        r.shadow_tint_rgb[1] = 0.21f;
        r.shadow_tint_rgb[2] = 0.18f;
        break;
    case kPresetGoldStatue:
        r.preset = kPresetGoldStatue;
        r.flags = kFlagEnabled | kFlagFresnelRim;
        r.tint_rgb[0] = 1.00f;
        r.tint_rgb[1] = 0.78f;
        r.tint_rgb[2] = 0.28f;
        r.tint_strength = 0.88f;
        r.emissive_rgb[0] = 1.00f;
        r.emissive_rgb[1] = 0.74f;
        r.emissive_rgb[2] = 0.20f;
        r.emissive_strength = 0.06f;
        r.rim_rgb[0] = 1.00f;
        r.rim_rgb[1] = 0.88f;
        r.rim_rgb[2] = 0.48f;
        r.rim_strength = 0.75f;
        r.rim_power = 3.2f;
        r.roughness_bias = -0.58f;
        r.metallic = 0.95f;
        r.exposure = 0.18f;
        r.saturation = 1.22f;
        r.contrast = 1.20f;
        r.shadow_tint_rgb[0] = 0.28f;
        r.shadow_tint_rgb[1] = 0.18f;
        r.shadow_tint_rgb[2] = 0.05f;
        break;
    case kPresetSilhouette:
        r.preset = kPresetSilhouette;
        r.flags = kFlagEnabled | kFlagUnlit | kFlagOutline | kFlagFresnelRim;
        r.tint_rgb[0] = 0.06f;
        r.tint_rgb[1] = 0.07f;
        r.tint_rgb[2] = 0.10f;
        r.tint_strength = 0.96f;
        r.emissive_rgb[0] = 0.04f;
        r.emissive_rgb[1] = 0.05f;
        r.emissive_rgb[2] = 0.08f;
        r.emissive_strength = 0.0f;
        r.rim_rgb[0] = 0.95f;
        r.rim_rgb[1] = 0.32f;
        r.rim_rgb[2] = 0.38f;
        r.rim_strength = 1.35f;
        r.rim_power = 3.6f;
        r.roughness_bias = 0.50f;
        r.metallic = 0.0f;
        r.outline_width = 1.5f;
        r.exposure = -1.60f;
        r.saturation = 0.10f;
        r.contrast = 1.40f;
        r.shadow_tint_rgb[0] = 0.03f;
        r.shadow_tint_rgb[1] = 0.03f;
        r.shadow_tint_rgb[2] = 0.05f;
        break;
    case kPresetRimLit:
        r.preset = kPresetRimLit;
        r.flags = kFlagEnabled | kFlagFresnelRim;
        r.rim_rgb[0] = 0.35f;
        r.rim_rgb[1] = 0.85f;
        r.rim_rgb[2] = 1.00f;
        r.rim_strength = 1.85f;
        r.rim_power = 2.6f;
        r.roughness_bias = -0.10f;
        r.metallic = 0.0f;
        r.exposure = 0.06f;
        r.saturation = 1.08f;
        r.contrast = 1.08f;
        break;
    case kPresetDefault:
    default:
        break;
    }
    return r;
}

struct Config {
    std::uint32_t sequence = 0;
    std::uint32_t count = 0;
    std::uint32_t flags = 0;
    std::array<Row, kMaxSlots> rows{};

    bool muted() const noexcept { return (flags & kHeaderFlagMuted) != 0; }

    const Row* find(std::uint32_t uid) const noexcept {
        for (std::uint32_t i = 0; i < count && i < kMaxSlots; ++i)
            if (rows[i].uid == uid)
                return &rows[i];
        return nullptr;
    }

    std::uint32_t enabled_count() const noexcept {
        if (muted())
            return 0;
        std::uint32_t n = 0;
        for (std::uint32_t i = 0; i < count && i < kMaxSlots; ++i)
            if ((rows[i].flags & kFlagEnabled) != 0)
                ++n;
        return n;
    }

    bool active() const noexcept { return enabled_count() > 0; }
};

inline bool finite_in(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

inline bool valid_rgb(const float rgb[3]) noexcept {
    return finite_in(rgb[0], 0.0f, 1.0f) && finite_in(rgb[1], 0.0f, 1.0f) &&
           finite_in(rgb[2], 0.0f, 1.0f);
}

inline bool valid_row(const Row& r) noexcept {
    if ((r.flags & ~kFlagMask) != 0 || r.preset >= kPresetCount)
        return false;
    if (r.toon_bands != 0 && (r.toon_bands < 2 || r.toon_bands > 6))
        return false;
    if (r.reserved[0] != 0 || r.reserved[1] != 0)
        return false;
    if (!valid_rgb(r.tint_rgb) || !finite_in(r.tint_strength, 0.0f, 1.0f))
        return false;
    if (!valid_rgb(r.emissive_rgb) || !finite_in(r.emissive_strength, 0.0f, 4.0f))
        return false;
    if (!valid_rgb(r.rim_rgb) || !finite_in(r.rim_strength, 0.0f, 3.0f) ||
        !finite_in(r.rim_power, 1.0f, 8.0f))
        return false;
    if (!finite_in(r.roughness_bias, -1.0f, 1.0f) || !finite_in(r.metallic, 0.0f, 1.0f) ||
        !finite_in(r.outline_width, 0.0f, 3.0f))
        return false;
    if (!finite_in(r.exposure, -2.0f, 2.0f) || !finite_in(r.saturation, 0.0f, 2.0f) ||
        !finite_in(r.contrast, 0.5f, 2.0f))
        return false;
    if (!valid_rgb(r.shadow_tint_rgb))
        return false;
    return true;
}

inline bool decode(const WireBlock& block, Config& out) noexcept {
    const Header& h = block.header;
    if (std::memcmp(h.magic, kMagic, sizeof(kMagic)) != 0 || h.abi != kAbi ||
        (h.sequence & 1u) != 0 || h.count > kMaxSlots || (h.flags & ~kHeaderFlagMask) != 0 ||
        h.reserved[0] != 0 || h.reserved[1] != 0)
        return false;
    Config decoded{};
    decoded.sequence = h.sequence;
    decoded.flags = h.flags & kHeaderFlagMask;
    for (std::uint32_t i = 0; i < h.count; ++i) {
        const Row& r = block.rows[i];
        if (!valid_row(r))
            return false;
        for (std::uint32_t j = 0; j < decoded.count; ++j)
            if (decoded.rows[j].uid == r.uid)
                return false;
        decoded.rows[decoded.count++] = r;
    }
    out = decoded;
    return true;
}

inline Row clamp_row(const Row& in) noexcept {
    Row r = default_row(in.uid);
    r.flags = in.flags & kFlagMask;
    r.preset = in.preset < kPresetCount ? in.preset : kPresetDefault;
    r.toon_bands = (in.toon_bands >= 2 && in.toon_bands <= 6) ? in.toon_bands : 0u;
    auto cf = [](float v, float lo, float hi, float def) noexcept -> float {
        return std::isfinite(v) ? (std::clamp)(v, lo, hi) : def;
    };
    for (int i = 0; i < 3; ++i) {
        r.tint_rgb[i] = cf(in.tint_rgb[i], 0.0f, 1.0f, r.tint_rgb[i]);
        r.emissive_rgb[i] = cf(in.emissive_rgb[i], 0.0f, 1.0f, r.emissive_rgb[i]);
        r.rim_rgb[i] = cf(in.rim_rgb[i], 0.0f, 1.0f, r.rim_rgb[i]);
        r.shadow_tint_rgb[i] = cf(in.shadow_tint_rgb[i], 0.0f, 1.0f, r.shadow_tint_rgb[i]);
    }
    r.tint_strength = cf(in.tint_strength, 0.0f, 1.0f, r.tint_strength);
    r.emissive_strength = cf(in.emissive_strength, 0.0f, 4.0f, r.emissive_strength);
    r.rim_strength = cf(in.rim_strength, 0.0f, 3.0f, r.rim_strength);
    r.rim_power = cf(in.rim_power, 1.0f, 8.0f, r.rim_power);
    r.roughness_bias = cf(in.roughness_bias, -1.0f, 1.0f, r.roughness_bias);
    r.metallic = cf(in.metallic, 0.0f, 1.0f, r.metallic);
    r.outline_width = cf(in.outline_width, 0.0f, 3.0f, r.outline_width);
    r.exposure = cf(in.exposure, -2.0f, 2.0f, r.exposure);
    r.saturation = cf(in.saturation, 0.0f, 2.0f, r.saturation);
    r.contrast = cf(in.contrast, 0.5f, 2.0f, r.contrast);
    r.reserved[0] = 0;
    r.reserved[1] = 0;
    return r;
}

inline WireBlock encode(const Config& cfg, std::uint32_t sequence = 0) noexcept {
    WireBlock blk{};
    std::memcpy(blk.header.magic, kMagic, sizeof(kMagic));
    blk.header.sequence = sequence & ~1u;
    blk.header.abi = kAbi;
    blk.header.flags = cfg.flags & kHeaderFlagMask;
    const std::uint32_t n =
        (std::min)(cfg.count, static_cast<std::uint32_t>(kMaxSlots));
    std::uint32_t written = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        const Row clamped = clamp_row(cfg.rows[i]);
        bool dup = false;
        for (std::uint32_t j = 0; j < written; ++j)
            if (blk.rows[j].uid == clamped.uid)
                dup = true;
        if (!dup)
            blk.rows[written++] = clamped;
    }
    blk.header.count = written;
    return blk;
}

}  // namespace dolly::actor_look_wire
