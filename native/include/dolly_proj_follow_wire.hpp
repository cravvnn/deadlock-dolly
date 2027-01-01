#pragma once
// Projectile-Follow v2 & Attach ADS Sub-Framing wire block (DLYPRJ02).
// Extends DLYKFD01 with per-ability-slot filtering (slots 1..4), blend_in /
// blend_out / hold timers, particle-CP fallback for VFX-only casts, Attach
// aiming (ADS) sub-camera offsets, and minimap invert_map flag.
// Lives in the unused tail of the DLYCON01 page strictly after DLYKFD01
// (2,327,680..2,327,808 <= 2,330,624 -> 0-byte SHM growth).
#include "dolly_protocol.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dolly::proj_follow_wire {

constexpr std::size_t kOffset = kEditorStageConstraintsOffset + 13440;
constexpr std::uint32_t kAbi = 1;
constexpr char kMagic[8] = {'D', 'L', 'Y', 'P', 'R', 'J', '0', '2'};

constexpr std::uint32_t kFlagParticleFallback = 1u << 0;
constexpr std::uint32_t kFlagAttachAiming = 1u << 1;
constexpr std::uint32_t kFlagAimingZoomGame = 1u << 2;
constexpr std::uint32_t kFlagInvertMap = 1u << 3;
constexpr std::uint32_t kFlagAllowOtherOwners = 1u << 4;

constexpr std::uint32_t kAngleChase = 0;
constexpr std::uint32_t kAngleSide = 1;
constexpr std::uint32_t kAngleFront = 2;
constexpr std::uint32_t kAngleCount = 3;

constexpr std::uint32_t kSlot1 = 1u << 0;
constexpr std::uint32_t kSlot2 = 1u << 1;
constexpr std::uint32_t kSlot3 = 1u << 2;
constexpr std::uint32_t kSlot4 = 1u << 3;
constexpr std::uint32_t kSlotAll = kSlot1 | kSlot2 | kSlot3 | kSlot4;

// SetProjectileFollowV2 (EditorAction 281) op codes passed in value:
constexpr std::uint32_t kOpSetSlotsAndTiming = 0; // pose[0]=slot_mask, pose[1]=blend_in, pose[2]=blend_out, pose[3]=hold, pose[4]=particle_fallback
constexpr std::uint32_t kOpSetAiming = 1;         // pose[0]=enabled, pose[1..3]=offset xyz, pose[4]=fov, pose[5]=zoom_game, pose[6]=blend_s
constexpr std::uint32_t kOpSetAimingRot = 2;      // pose[0..2]=rotate pyr, pose[3]=hold_s
constexpr std::uint32_t kOpSetInvertMap = 3;      // pose[0]=0|1
constexpr std::uint32_t kOpSetFramingV3 = 4;      // pose[0]=allow_other_owners, pose[1]=camera_angle (0..2), pose[2]=side_offset (-400..400)
constexpr std::uint32_t kOpSetTargetAndBake = 5;  // pose[0]=explicit_target_entity (0=auto), pose[1]=bake_to_path (0|1)

#pragma pack(push, 1)
struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t slot_mask;
    float blend_in_s;
    float blend_out_s;
    float hold_s;
    float aiming_fov;
    float aiming_offset[3];
    float aiming_rotate[3];
    float aiming_blend_s;
    float aiming_hold_s;
    float side_offset;
    std::uint32_t camera_angle;
    std::uint32_t owner_entity_offset;
    std::uint32_t pawn_controller_offset;
    std::uint32_t reserved[10];
};
#pragma pack(pop)

static_assert(sizeof(Wire) == 128, "DLYPRJ02 layout must match Python");
static_assert(offsetof(Wire, sequence) == 8, "Seqlocked DLYPRJ02 layout");
static_assert(kOffset == 2327680, "DLYPRJ02 offset");
static_assert(kOffset + sizeof(Wire) <=
                  kEditorStageConstraintsOffset + kEditorStageConstraintsPageBytes,
              "DLYPRJ02 fits in DLYCON01 page tail");

struct Config {
    std::uint32_t sequence = 0;
    std::uint32_t slot_mask = kSlotAll;
    bool particle_fallback = true;
    bool attach_aiming = false;
    bool aiming_zoom_game = true;
    bool invert_map = false;
    bool allow_other_owners = false;
    float blend_in_s = 0.25f;
    float blend_out_s = 0.35f;
    float hold_s = 0.50f;
    float aiming_fov = 0.0f;
    float aiming_offset[3]{0.0f, 0.0f, 0.0f};
    float aiming_rotate[3]{0.0f, 0.0f, 0.0f};
    float aiming_blend_s = 0.18f;
    float aiming_hold_s = 0.10f;
    float side_offset = 0.0f;
    std::uint32_t camera_angle = kAngleChase;
    std::uint32_t owner_entity_offset = 0;
    std::uint32_t pawn_controller_offset = 0;

    bool slot_allowed(int slot_1_to_4) const noexcept {
        if (slot_1_to_4 < 1 || slot_1_to_4 > 4)
            return (slot_mask & kSlotAll) == kSlotAll;
        return (slot_mask & (1u << unsigned(slot_1_to_4 - 1))) != 0u;
    }
};

inline bool finite_in(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

inline bool valid_schema_offset(std::uint32_t off) noexcept {
    return off == 0u || (off >= 8u && off <= 0x8000u);
}

inline bool decode(const Wire& w, Config& out) noexcept {
    if (std::memcmp(w.magic, kMagic, sizeof(kMagic)) != 0 || w.abi != kAbi || (w.sequence & 1u))
        return false;
    if (!finite_in(w.blend_in_s, 0.0f, 5.0f) || !finite_in(w.blend_out_s, 0.0f, 5.0f) ||
        !finite_in(w.hold_s, 0.0f, 10.0f) || !finite_in(w.aiming_fov, 0.0f, 150.0f) ||
        !finite_in(w.aiming_blend_s, 0.0f, 3.0f) || !finite_in(w.aiming_hold_s, 0.0f, 5.0f) ||
        !finite_in(w.side_offset, -400.0f, 400.0f) || w.camera_angle >= kAngleCount ||
        !valid_schema_offset(w.owner_entity_offset) ||
        !valid_schema_offset(w.pawn_controller_offset))
        return false;
    for (int i = 0; i < 3; ++i)
        if (!finite_in(w.aiming_offset[i], -500.0f, 500.0f) ||
            !finite_in(w.aiming_rotate[i], -180.0f, 180.0f))
            return false;
    Config c{};
    c.sequence = w.sequence;
    c.slot_mask = (w.slot_mask & kSlotAll) ? (w.slot_mask & kSlotAll) : kSlotAll;
    c.particle_fallback = (w.flags & kFlagParticleFallback) != 0;
    c.attach_aiming = (w.flags & kFlagAttachAiming) != 0;
    c.aiming_zoom_game = (w.flags & kFlagAimingZoomGame) != 0;
    c.invert_map = (w.flags & kFlagInvertMap) != 0;
    c.allow_other_owners = (w.flags & kFlagAllowOtherOwners) != 0;
    c.blend_in_s = w.blend_in_s;
    c.blend_out_s = w.blend_out_s;
    c.hold_s = w.hold_s;
    c.aiming_fov = w.aiming_fov;
    for (int i = 0; i < 3; ++i) {
        c.aiming_offset[i] = w.aiming_offset[i];
        c.aiming_rotate[i] = w.aiming_rotate[i];
    }
    c.aiming_blend_s = w.aiming_blend_s;
    c.aiming_hold_s = w.aiming_hold_s;
    c.side_offset = w.side_offset;
    c.camera_angle = w.camera_angle;
    c.owner_entity_offset = w.owner_entity_offset;
    c.pawn_controller_offset = w.pawn_controller_offset;
    out = c;
    return true;
}

inline Wire encode(const Config& c, std::uint32_t sequence = 0) noexcept {
    Wire w{};
    std::memcpy(w.magic, kMagic, sizeof(kMagic));
    w.sequence = sequence & ~1u;
    w.abi = kAbi;
    w.flags = (c.particle_fallback ? kFlagParticleFallback : 0u) |
              (c.attach_aiming ? kFlagAttachAiming : 0u) |
              (c.aiming_zoom_game ? kFlagAimingZoomGame : 0u) |
              (c.invert_map ? kFlagInvertMap : 0u) |
              (c.allow_other_owners ? kFlagAllowOtherOwners : 0u);
    w.slot_mask = (c.slot_mask & kSlotAll) ? (c.slot_mask & kSlotAll) : kSlotAll;
    w.blend_in_s = std::clamp(c.blend_in_s, 0.0f, 5.0f);
    w.blend_out_s = std::clamp(c.blend_out_s, 0.0f, 5.0f);
    w.hold_s = std::clamp(c.hold_s, 0.0f, 10.0f);
    w.aiming_fov = std::clamp(c.aiming_fov, 0.0f, 150.0f);
    for (int i = 0; i < 3; ++i) {
        w.aiming_offset[i] = std::clamp(c.aiming_offset[i], -500.0f, 500.0f);
        w.aiming_rotate[i] = std::clamp(c.aiming_rotate[i], -180.0f, 180.0f);
    }
    w.aiming_blend_s = std::clamp(c.aiming_blend_s, 0.0f, 3.0f);
    w.aiming_hold_s = std::clamp(c.aiming_hold_s, 0.0f, 5.0f);
    w.side_offset = std::clamp(c.side_offset, -400.0f, 400.0f);
    w.camera_angle = (c.camera_angle < kAngleCount) ? c.camera_angle : kAngleChase;
    w.owner_entity_offset = valid_schema_offset(c.owner_entity_offset) ? c.owner_entity_offset : 0u;
    w.pawn_controller_offset =
        valid_schema_offset(c.pawn_controller_offset) ? c.pawn_controller_offset : 0u;
    return w;
}

} // namespace dolly::proj_follow_wire
