#pragma once
// Native Clean Kill-Feed Overlay & Replay Follow-Only Projectile Config (Drop 2: C3-4)
// wire contract.
//
// Seqlocked 128-byte block DLYKFD01 placed inside the free tail of DLYCON01
// immediately after DLYODOF1 (offset 2,327,552; zero kMappingBytes growth).
// Carries per-player team slots (player_teams[32]) so DLYKILL1 stays ABI-1 untouched.
//
// Deliberately outside `namespace dolly` to avoid bridge_win.cpp anonymous-namespace
// ambiguity under MSVC.

#include "dolly_optical_dof_wire.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

namespace killfeed_wire {

inline constexpr char kMagic[8] = {'D', 'L', 'Y', 'K', 'F', 'D', '0', '1'};
inline constexpr std::uint32_t kAbi = 1;
inline constexpr std::size_t kOffset = ::optical_dof::kWireOffset + sizeof(::optical_dof::Wire);

inline constexpr std::uint32_t kFlagEnabled = 1u << 0;
inline constexpr std::uint32_t kFlagShowPortraits = 1u << 1;
inline constexpr std::uint32_t kFlagTeamColors = 1u << 2;
inline constexpr std::uint32_t kFlagIncludeObjectives = 1u << 3;
inline constexpr std::uint32_t kFlagProjectileFollow = 1u << 4;
inline constexpr std::uint32_t kFlagProjectileReturnHero = 1u << 5;
inline constexpr std::uint32_t kFlagTruePovActive = 1u << 6;
inline constexpr std::uint32_t kFlagAllyEnemyMinimap = 1u << 7;
inline constexpr std::uint32_t kFlagMask = 0xFFu;

enum FilterMode : std::uint8_t {
    kFilterAll = 0,
    kFilterFollowedHero = 1,
    kFilterFollowedTeam = 2,
    kFilterSpecificPlayer = 3,
    kFilterKillsOnly = 4,
    kFilterDeathsOnly = 5,
    kFilterCount = 6,
};

enum Corner : std::uint8_t {
    kCornerTopRight = 0,
    kCornerTopLeft = 1,
    kCornerBottomRight = 2,
    kCornerBottomLeft = 3,
    kCornerCount = 4,
};

inline constexpr std::uint8_t kTeamAny = 0;
inline constexpr std::uint8_t kTeamAmber = 2;
inline constexpr std::uint8_t kTeamSapphire = 3;

inline constexpr std::uint8_t kMinRows = 1;
inline constexpr std::uint8_t kMaxRows = 8;
inline constexpr std::uint8_t kDefRows = 5;
inline constexpr float kMinDurationS = 1.0f;
inline constexpr float kMaxDurationS = 15.0f;
inline constexpr float kDefDurationS = 5.5f;
inline constexpr float kMinFadeS = 0.0f;
inline constexpr float kMaxFadeS = 3.0f;
inline constexpr float kDefFadeS = 0.5f;
inline constexpr float kMinScale = 0.65f;
inline constexpr float kMaxScale = 1.60f;
inline constexpr float kDefScale = 1.0f;
inline constexpr float kDefProjBehind = 120.0f;
inline constexpr float kDefProjHeight = 32.0f;
inline constexpr float kDefProjReturnS = 0.6f;

#pragma pack(push, 1)
struct Wire {
    char magic[8];               // +0   "DLYKFD01"
    std::uint32_t sequence;      // +8   seqlock
    std::uint32_t abi;           // +12  1
    std::uint32_t flags;         // +16  kFlag*
    std::uint32_t target_player; // +20  userid/slot for kFilterSpecificPlayer
    std::uint8_t filter_mode;    // +24  FilterMode
    std::uint8_t target_team;    // +25  0=Any, 2=Amber, 3=Sapphire
    std::uint8_t corner;         // +26  Corner
    std::uint8_t max_rows;       // +27  1..8
    float duration_s;            // +28
    float fade_s;                // +32
    float scale;                 // +36
    float proj_behind;           // +40  Follow-only projectile camera distance behind
    float proj_height;           // +44  Follow-only projectile camera height offset
    float proj_return_s;         // +48  Detonation blend-back duration (seconds)
    std::uint32_t proj_target;   // +52  0 = auto latest from followed hero, else entity_index
    std::uint8_t player_teams[32]; // +56..+87  team id per DLYKILL1 player slot (0/2/3)
    std::uint32_t followed_userid; // +88  current followed hero's replay userid (0 if unknown)
    std::uint8_t followed_team;  // +92  2=Amber, 3=Sapphire, 0=Unknown
    std::uint8_t reserved_b[3];  // +93..+95
    std::uint32_t reserved[8];   // +96..+127
};
#pragma pack(pop)

static_assert(sizeof(Wire) == 128, "DLYKFD01 wire block is 128 bytes");
static_assert(offsetof(Wire, sequence) == 8, "DLYKFD01 seqlock offset");
static_assert(offsetof(Wire, player_teams) == 56, "DLYKFD01 player_teams offset");
static_assert(kOffset == 2327552, "DLYKFD01 sits right after DLYODOF1 in DLYCON01 tail");
static_assert(kOffset + sizeof(Wire) <= dolly::kEditorStageConstraintsOffset +
                                            dolly::kEditorStageConstraintsPageBytes,
              "DLYKFD01 fits inside the DLYCON01 16 KiB tail");

struct Config {
    std::uint32_t flags = kFlagShowPortraits | kFlagTeamColors | kFlagProjectileReturnHero;
    std::uint32_t target_player = 0;
    std::uint8_t filter_mode = kFilterAll;
    std::uint8_t target_team = kTeamAny;
    std::uint8_t corner = kCornerTopRight;
    std::uint8_t max_rows = kDefRows;
    float duration_s = kDefDurationS;
    float fade_s = kDefFadeS;
    float scale = kDefScale;
    float proj_behind = kDefProjBehind;
    float proj_height = kDefProjHeight;
    float proj_return_s = kDefProjReturnS;
    std::uint32_t proj_target = 0;
    std::uint8_t player_teams[32]{};
    std::uint32_t followed_userid = 0;
    std::uint8_t followed_team = kTeamAny;

    bool enabled() const noexcept { return (flags & kFlagEnabled) != 0; }
    bool show_portraits() const noexcept { return (flags & kFlagShowPortraits) != 0; }
    bool team_colors() const noexcept { return (flags & kFlagTeamColors) != 0; }
    bool include_objectives() const noexcept { return (flags & kFlagIncludeObjectives) != 0; }
    bool projectile_follow() const noexcept { return (flags & kFlagProjectileFollow) != 0; }
    bool projectile_return_hero() const noexcept {
        return (flags & kFlagProjectileReturnHero) != 0;
    }
    bool true_pov_active() const noexcept { return (flags & kFlagTruePovActive) != 0; }
    bool ally_enemy_minimap() const noexcept { return (flags & kFlagAllyEnemyMinimap) != 0; }
};

inline float clamp_f(float v, float lo, float hi) noexcept {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline std::optional<Config> decode(const Wire& w) noexcept {
    if (std::memcmp(w.magic, kMagic, sizeof(kMagic)) != 0 || (w.sequence & 1u) != 0 ||
        w.abi != kAbi || (w.flags & ~kFlagMask) != 0 || w.filter_mode >= kFilterCount ||
        w.corner >= kCornerCount)
        return std::nullopt;
    const float vals[] = {w.duration_s, w.fade_s,      w.scale,
                          w.proj_behind, w.proj_height, w.proj_return_s};
    for (float f : vals) {
        if (!std::isfinite(f))
            return std::nullopt;
    }
    Config c;
    c.flags = w.flags & kFlagMask;
    c.target_player = w.target_player;
    c.filter_mode = w.filter_mode;
    c.target_team = (w.target_team == kTeamAmber || w.target_team == kTeamSapphire)
                        ? w.target_team
                        : kTeamAny;
    c.corner = w.corner;
    c.max_rows = w.max_rows < kMinRows ? kMinRows : (w.max_rows > kMaxRows ? kMaxRows : w.max_rows);
    c.duration_s = clamp_f(w.duration_s, kMinDurationS, kMaxDurationS);
    c.fade_s = clamp_f(w.fade_s, kMinFadeS, kMaxFadeS);
    c.scale = clamp_f(w.scale, kMinScale, kMaxScale);
    c.proj_behind = clamp_f(w.proj_behind, 24.0f, 900.0f);
    c.proj_height = clamp_f(w.proj_height, -200.0f, 300.0f);
    c.proj_return_s = clamp_f(w.proj_return_s, 0.0f, 3.0f);
    c.proj_target = w.proj_target;
    std::memcpy(c.player_teams, w.player_teams, sizeof(c.player_teams));
    c.followed_userid = w.followed_userid;
    c.followed_team = (w.followed_team == kTeamAmber || w.followed_team == kTeamSapphire)
                          ? w.followed_team
                          : kTeamAny;
    return c;
}

}  // namespace killfeed_wire
