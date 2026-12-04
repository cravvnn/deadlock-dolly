#pragma once
// The editor's lens rain block: the shot's lens rain switch and look controls.
//
// dolly/weather.py mirrors this layout (LENS_WIRE_*) and the ranges (LENS_RANGES);
// tests assert the two stay in step. Do not wrap this header in a namespace named
// `dolly` (see AGENTS.md rule 1).

#include "dolly_lens_rain.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

namespace lens_rain {

constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'L', 'E', 'N', 'S', '1'};
constexpr std::uint32_t kWireAbi = 1;
constexpr std::uint32_t kWireFlagEnabled = 1;
// Published seqlocked in the shared mapping (magic at 0, sequence at 8, ABI at 12),
// in the gap between the replay events block and the cinematic status.
constexpr std::size_t kWireOffset = 2 * 1024 * 1024 + 59392;

struct Range {
    float low, high;
};
// Controls in wire and drawer order: amount, size, slide, trails, refraction, softness.
constexpr Range kRanges[6] = {{0.0f, 1.0f}, {0.3f, 3.0f}, {0.0f, 2.0f},
                              {0.0f, 1.0f}, {0.0f, 2.0f}, {0.0f, 1.0f}};

#pragma pack(push, 1)
struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    // Shot start tick: seeds the shot's drops.
    std::int32_t start_tick;
    float amount;
    float size;
    float slide;
    float trails;
    float refraction;
    float softness;
};
#pragma pack(pop)
static_assert(sizeof(Wire) == 48, "Python lens rain wire layout must match");
static_assert(offsetof(Wire, sequence) == 8, "Seqlocked block layout");
static_assert(offsetof(Wire, amount) == 24, "Python lens rain wire layout must match");

// ABI 2 appends the surface extras (dolly/weather.py LENS_WIRE_FORMAT_EXTRAS): the
// lens Motion reaction and the env pass's Wet ground, both 0..1. The editor keeps
// publishing the exact ABI 1 block while both are 0, so the reader takes either.
constexpr std::uint32_t kWireAbiExtras = 2;
constexpr Range kMotionReactionRange{0.0f, 1.0f};
constexpr Range kWetGroundRange{0.0f, 1.0f};
#pragma pack(push, 1)
// The ABI 1 fields (the same layout as Wire) and then the extras, flat so the
// seqlock reader finds `sequence` directly.
struct WireExtras {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::int32_t start_tick;
    float amount;
    float size;
    float slide;
    float trails;
    float refraction;
    float softness;
    float motion_reaction;
    float wet_ground;

    Wire base() const noexcept {
        Wire wire;
        std::memcpy(&wire, this, sizeof(Wire));
        return wire;
    }
};
#pragma pack(pop)
static_assert(sizeof(WireExtras) == 56, "Python lens rain ABI 2 wire layout must match");
static_assert(offsetof(WireExtras, sequence) == offsetof(Wire, sequence) &&
                  offsetof(WireExtras, softness) == offsetof(Wire, softness),
              "ABI 2 starts with the ABI 1 block");
static_assert(offsetof(WireExtras, motion_reaction) == 48, "Extras follow the ABI 1 block");
static_assert(kWireOffset + sizeof(WireExtras) <= 2 * 1024 * 1024 + 59456,
              "Lens rain extras fit before the hero trails block");

struct Controls {
    bool enabled = false;
    Settings look;
    float motion_reaction = 0.0f; // 0..1, 0 = the legacy lens
    float wet_ground = 0.0f;      // 0..1, 0 = no wet ground (the legacy env pass)
};

inline bool in_range(float value, Range range) noexcept {
    return std::isfinite(value) && value >= range.low && value <= range.high;
}

// Rejects the wrong magic or ABI, unknown flag bits, a negative start tick and any
// value outside its range. A zeroed block (nothing published yet) is rejected too.
inline std::optional<Controls> decode(const Wire& wire) noexcept {
    if (std::memcmp(wire.magic, kWireMagic, sizeof(wire.magic)) != 0 || wire.abi != kWireAbi ||
        (wire.flags & ~kWireFlagEnabled) != 0 || wire.start_tick < 0)
        return std::nullopt;
    const float values[6] = {wire.amount, wire.size,       wire.slide,
                             wire.trails, wire.refraction, wire.softness};
    for (int i = 0; i < 6; ++i)
        if (!in_range(values[i], kRanges[i]))
            return std::nullopt;
    Controls c;
    c.enabled = (wire.flags & kWireFlagEnabled) != 0;
    c.look.amount = wire.amount;
    c.look.size = wire.size;
    c.look.slide = wire.slide;
    c.look.trails = wire.trails;
    c.look.refraction = wire.refraction;
    c.look.softness = wire.softness;
    // A fixed scramble of the shot start keeps neighbouring shots visibly different.
    c.look.seed = static_cast<std::uint32_t>(wire.start_tick) * 2654435761u ^ 0x1e35a7bdu;
    return c;
}

// An ABI 1 block (extras read as 0, whatever the trailing bytes hold) or an ABI 2
// block whose extras are finite and in range.
inline std::optional<Controls> decode(const WireExtras& wire) noexcept {
    if (wire.abi == kWireAbi)
        return decode(wire.base());
    if (wire.abi != kWireAbiExtras || !in_range(wire.motion_reaction, kMotionReactionRange) ||
        !in_range(wire.wet_ground, kWetGroundRange))
        return std::nullopt;
    Wire legacy = wire.base();
    legacy.abi = kWireAbi;
    auto c = decode(legacy);
    if (!c)
        return std::nullopt;
    c->motion_reaction = wire.motion_reaction;
    c->wet_ground = wire.wet_ground;
    return c;
}

// The surface extras' drawer actions (SetLensMotionReaction, SetWetGround): 0..1.
inline bool valid_extra_value(double value) noexcept {
    return std::isfinite(value) && value >= 0.0 && value <= 1.0;
}

// In-game Scene drawer controls in EditorAction order from SetLensRain: the switch,
// then the six look controls. Whether `value` is valid for the control at `index`.
inline bool valid_panel_value(unsigned index, double value) noexcept {
    if (!std::isfinite(value))
        return false;
    if (index == 0)
        return value == 0.0 || value == 1.0;
    if (index > 6)
        return false;
    const Range r = kRanges[index - 1];
    return value >= r.low && value <= r.high;
}

} // namespace lens_rain
