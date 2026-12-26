#pragma once
// Stage + Replay Light Mounts, Per-Light Hero-Only Isolation, and Spotlight Beam Haze
// (Drop 2: C3-1 + C3-3) wire contract.
//
// Seqlocked 8 KiB page DLYLGT02 appended strictly at offset 2,330,624 right after
// DLYCON01 so no existing block offset moves. Deliberately outside `namespace dolly`
// to avoid bridge_win.cpp anonymous-namespace ambiguity under MSVC.

#include "dolly_protocol.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace light_mount_wire {

inline constexpr char kMagic[8] = {'D', 'L', 'Y', 'L', 'G', 'T', '0', '2'};
inline constexpr std::uint32_t kAbi = 1;
inline constexpr std::size_t kOffset = dolly::kEditorSceneLightMountOffset;
inline constexpr std::size_t kPageBytes = dolly::kEditorSceneLightMountPageBytes;
inline constexpr std::uint32_t kMaxRows = 64;

// Target UID bit indicating a live Replay hero entity index (low 14 bits = entity_index)
// matching dolly_viewport_pick.hpp kPickReplayUidBit.
inline constexpr std::uint32_t kReplayUidBit = 0x80000000u;

enum MountMode : std::uint8_t {
    kMountWorld = 0,
    kMountCamera = 1,
    kMountMounted = 2,
    kMountChase = 3,
    kMountDrone = 4,
    kMountOrbit = 5,
    kMountModeCount = 6,
};

enum LockOnMode : std::uint8_t {
    kLockOff = 0,
    kLockTarget = 1,
    kLockModeCount = 2,
};

enum AnchorPoint : std::uint8_t {
    kAnchorOrigin = 0,
    kAnchorPelvis = 1,
    kAnchorChest = 2,
    kAnchorHead = 3,
    kAnchorHandL = 4,
    kAnchorHandR = 5,
    kAnchorCount = 6,
};

enum IsolationMode : std::uint8_t {
    kIsoOff = 0,
    kIsoAllHeroes = 1,
    kIsoSpecificHero = 2,
    kIsoModeCount = 3,
};

inline constexpr std::uint8_t kHazeFlagEnabled = 1u << 0;
inline constexpr std::uint8_t kHazeFlagMask = 1u;

inline constexpr float kMaxOffset = 8192.0f;
inline constexpr float kMaxOrbitSpeed = 720.0f;
inline constexpr float kMaxLagSeconds = 4.0f;
inline constexpr float kMinHazeIntensity = 0.0f;
inline constexpr float kMaxHazeIntensity = 2.5f;
inline constexpr float kDefHazeIntensity = 0.65f;
inline constexpr float kMinHazeG = 0.0f;
inline constexpr float kMaxHazeG = 0.92f;
inline constexpr float kDefHazeG = 0.55f;
inline constexpr float kMinHazeFalloff = 0.2f;
inline constexpr float kMaxHazeFalloff = 4.0f;
inline constexpr float kDefHazeFalloff = 1.2f;

#pragma pack(push, 1)
struct Header {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t count;
    std::uint32_t reserved[2];
};

struct Row {
    std::uint32_t uid;
    std::uint8_t mount_mode;
    std::uint8_t lock_on_mode;
    std::uint8_t mount_anchor;
    std::uint8_t lock_anchor;
    std::uint8_t isolation_mode;
    std::uint8_t haze_flags;
    std::uint16_t reserved_u16;
    std::uint32_t mount_target_uid;
    std::uint32_t lock_target_uid;
    std::uint32_t isolation_target_uid;
    float offset[3];
    float orbit_speed_deg;
    float lag_seconds;
    float haze_intensity;
    float haze_scatter_g;
    float haze_falloff;
    float reserved_f32[2];
};

struct Block {
    Header header;
    Row rows[kMaxRows];
};
#pragma pack(pop)

static_assert(sizeof(Header) == 32, "DLYLGT02 header is 32 bytes");
static_assert(sizeof(Row) == 64, "DLYLGT02 row is 64 bytes");
static_assert(sizeof(Block) == 4128 && sizeof(Block) <= kPageBytes,
              "DLYLGT02 fits inside its 8 KiB page");
static_assert(offsetof(Header, sequence) == 8, "DLYLGT02 seqlock sequence offset");
static_assert(kOffset == 2330624, "DLYLGT02 sits strictly after DLYCON01");
static_assert(kOffset + kPageBytes <= dolly::kMappingBytes,
              "DLYLGT02 page fits inside kMappingBytes");

inline bool valid_header(const Header& h) noexcept {
    return std::memcmp(h.magic, kMagic, sizeof(kMagic)) == 0 && (h.sequence & 1u) == 0 &&
           h.abi == kAbi && h.flags == 0 && h.count <= kMaxRows;
}

inline bool valid_row(const Row& r) noexcept {
    if (r.uid == 0 || r.mount_mode >= kMountModeCount || r.lock_on_mode >= kLockModeCount ||
        r.mount_anchor >= kAnchorCount || r.lock_anchor >= kAnchorCount ||
        r.isolation_mode >= kIsoModeCount || (r.haze_flags & ~kHazeFlagMask) != 0)
        return false;
    const float vals[] = {r.offset[0],    r.offset[1],     r.offset[2],
                          r.orbit_speed_deg, r.lag_seconds,
                          r.haze_intensity, r.haze_scatter_g, r.haze_falloff};
    for (float f : vals) {
        if (!std::isfinite(f))
            return false;
    }
    if (std::fabs(r.offset[0]) > kMaxOffset || std::fabs(r.offset[1]) > kMaxOffset ||
        std::fabs(r.offset[2]) > kMaxOffset)
        return false;
    if (std::fabs(r.orbit_speed_deg) > kMaxOrbitSpeed)
        return false;
    if (r.lag_seconds < 0.0f || r.lag_seconds > kMaxLagSeconds)
        return false;
    return true;
}

inline float clamp_f(float v, float lo, float hi) noexcept {
    return v < lo ? lo : (v > hi ? hi : v);
}

}  // namespace light_mount_wire
