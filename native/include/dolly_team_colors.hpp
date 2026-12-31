#pragma once
// Replay Ally-green / Enemy-red HUD team-color classification and AOB pattern
// matching for Deadlock's client.dll.
//
// In replays, the local spectator controller always has m_iTeamNum == 1
// (Spectator). Deadlock's client.dll team-color classifiers (GetTeamColorType
// and GetEntityTeamColorType) short-circuit to Amber/Sapphire whenever the
// local controller's team is 0 or 1, before reading the
// citadel_use_spectator_team_colors ConVar.
//
// Rather than mutating local_controller->m_iTeamNum (which would disturb
// spectator/health-HUD invariants), hooking the two pure team-color classifier
// functions via unique byte patterns lets Dolly switch HUD/minimap/killfeed/
// healthbar colors cleanly to Ally-Green (2) / Enemy-Red (3) relative to the
// observed hero's team, with zero hardcoded RVAs and zero mutation of game
// entities.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dolly::team_colors {

inline constexpr std::uint8_t kTeamAmber = 2;
inline constexpr std::uint8_t kTeamSapphire = 3;
inline constexpr int kColorTypeFriendly = 2;
inline constexpr int kColorTypeEnemy = 3;

// Pure classifier: when observed_team is Amber (2) or Sapphire (3) and
// target_team is Amber (2) or Sapphire (3), returns 2 (Ally-Green) when they
// match and 3 (Enemy-Red) when they differ. Returns 0 to fall through to the
// game's original classifier (neutral, spectator, disabled, etc.).
constexpr int classify_pov_team_color(int target_team, std::uint8_t observed_team) noexcept {
    if ((observed_team != kTeamAmber && observed_team != kTeamSapphire) ||
        (target_team != int(kTeamAmber) && target_team != int(kTeamSapphire)))
        return 0;
    return target_team == int(observed_team) ? kColorTypeFriendly : kColorTypeEnemy;
}

struct PatternByte {
    std::uint8_t value;
    bool mask;  // true = exact match, false = wildcard
};

struct MatchResult {
    bool unique = false;
    std::size_t count = 0;
    std::size_t offset = 0;
};

inline MatchResult find_unique_pattern(const std::uint8_t* data, std::size_t size,
                                       const PatternByte* pattern,
                                       std::size_t pattern_len) noexcept {
    MatchResult result{};
    if (!data || !pattern || pattern_len == 0 || size < pattern_len)
        return result;
    const std::size_t limit = size - pattern_len;
    const std::uint8_t first = pattern[0].value;
    const bool first_masked = pattern[0].mask;
    for (std::size_t i = 0; i <= limit; ++i) {
        if (first_masked && data[i] != first)
            continue;
        bool ok = true;
        for (std::size_t j = 1; j < pattern_len; ++j) {
            if (pattern[j].mask && data[i + j] != pattern[j].value) {
                ok = false;
                break;
            }
        }
        if (ok) {
            if (result.count == 0)
                result.offset = i;
            ++result.count;
            if (result.count > 1)
                break;
        }
    }
    result.unique = result.count == 1;
    return result;
}

struct DiscoveredFunctions {
    bool ok = false;
    std::size_t team_fn_offset = 0;
    std::size_t entity_fn_offset = 0;
    std::uint32_t team_field_offset = 0;
    std::uint32_t team_cvar_ref_rva = 0;
    std::uint32_t entity_cvar_ref_rva = 0;
};

inline std::uint32_t read_u32_le(const std::uint8_t* p) noexcept {
    std::uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

inline std::int32_t read_i32_le(const std::uint8_t* p) noexcept {
    std::int32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

// Scans a .text buffer (starting at text_rva) for Deadlock's two pure
// team-color classifiers:
//   GetTeamColorType(int team)
//   GetEntityTeamColorType(C_BaseEntity* entity)
// Both must match uniquely, agree on the entity m_iTeamNum offset, and agree
// on the RIP-relative citadel_use_spectator_team_colors ConVar pointer slot.
inline DiscoveredFunctions discover_in_text(const std::uint8_t* text, std::size_t text_size,
                                            std::uint32_t text_rva) noexcept {
    constexpr PatternByte kTeamFnPattern[] = {
        {0x40, true}, {0x53, true}, {0x48, true}, {0x83, true}, {0xEC, true}, {0x20, true},
        {0x8B, true}, {0xD9, true}, {0xF7, true}, {0xC1, true}, {0xFB, true}, {0xFF, true},
        {0xFF, true}, {0xFF, true}, {0x74, true}, {0x00, false}, {0x33, true}, {0xC9, true},
        {0xE8, true}, {0x00, false}, {0x00, false}, {0x00, false}, {0x00, false},
        {0x48, true}, {0x85, true}, {0xC0, true}, {0x75, true}, {0x00, false},
        {0x33, true}, {0xC9, true}, {0xEB, true}, {0x00, false},
        // +32: movzx ecx, byte ptr [rax + disp32]  (0F B6 88 <disp32>)
        {0x0F, true}, {0xB6, true}, {0x88, true},
        {0x00, false}, {0x00, false}, {0x00, false}, {0x00, false},
        {0x83, true}, {0xF9, true}, {0x01, true}, {0x74, true}, {0x00, false},
        {0x85, true}, {0xC9, true}, {0x74, true}, {0x00, false},
        // +48: mov rax, [rip + disp32]  (48 8B 05 <disp32>)
        {0x48, true}, {0x8B, true}, {0x05, true},
        {0x00, false}, {0x00, false}, {0x00, false}, {0x00, false},
        {0x80, true}, {0x78, true}, {0x00, false}, {0x00, true}, {0x74, true}, {0x00, false},
        {0x83, true}, {0xFB, true}, {0x02, true}, {0x75, true}, {0x00, false},
        {0xB8, true}, {0x04, true}, {0x00, true}, {0x00, true}, {0x00, true},
    };
    constexpr PatternByte kEntityFnPattern[] = {
        {0x48, true}, {0x83, true}, {0xEC, true}, {0x28, true}, {0x48, true}, {0x85, true},
        {0xC9, true}, {0x75, true}, {0x00, false}, {0x33, true}, {0xC0, true}, {0x48, true},
        {0x83, true}, {0xC4, true}, {0x28, true}, {0xC3, true}, {0x48, true}, {0x89, true},
        {0x5C, true}, {0x24, true}, {0x20, true},
        // +21: movzx ebx, byte ptr [rcx + disp32]  (0F B6 99 <disp32>)
        {0x0F, true}, {0xB6, true}, {0x99, true},
        {0x00, false}, {0x00, false}, {0x00, false}, {0x00, false},
        {0xF6, true}, {0xC3, true}, {0xFB, true},
        {0x0F, true}, {0x84, true}, {0x00, false}, {0x00, false}, {0x00, false}, {0x00, false},
        {0x33, true}, {0xC9, true}, {0xE8, true},
        {0x00, false}, {0x00, false}, {0x00, false}, {0x00, false},
        {0x48, true}, {0x85, true}, {0xC0, true}, {0x75, true}, {0x00, false},
        {0x33, true}, {0xC9, true}, {0xEB, true}, {0x00, false},
        // +53: movzx ecx, byte ptr [rax + disp32]  (0F B6 88 <disp32>)
        {0x0F, true}, {0xB6, true}, {0x88, true},
        {0x00, false}, {0x00, false}, {0x00, false}, {0x00, false},
        {0x83, true}, {0xF9, true}, {0x01, true}, {0x74, true}, {0x00, false},
        {0x85, true}, {0xC9, true}, {0x74, true}, {0x00, false},
        // +69: mov rax, [rip + disp32]  (48 8B 05 <disp32>)
        {0x48, true}, {0x8B, true}, {0x05, true},
        {0x00, false}, {0x00, false}, {0x00, false}, {0x00, false},
        {0x80, true}, {0x78, true}, {0x00, false}, {0x00, true}, {0x74, true}, {0x00, false},
        {0x80, true}, {0xFB, true}, {0x02, true},
    };

    DiscoveredFunctions out{};
    const auto m1 = find_unique_pattern(text, text_size, kTeamFnPattern,
                                        sizeof(kTeamFnPattern) / sizeof(kTeamFnPattern[0]));
    const auto m2 = find_unique_pattern(text, text_size, kEntityFnPattern,
                                        sizeof(kEntityFnPattern) / sizeof(kEntityFnPattern[0]));
    if (!m1.unique || !m2.unique)
        return out;

    const std::uint32_t team_off_1 = read_u32_le(text + m1.offset + 35);
    const std::uint32_t team_off_2a = read_u32_le(text + m2.offset + 24);
    const std::uint32_t team_off_2b = read_u32_le(text + m2.offset + 56);
    if (team_off_1 == 0 || team_off_1 >= 0x2000 || team_off_1 != team_off_2a ||
        team_off_1 != team_off_2b)
        return out;

    const std::int32_t disp1 = read_i32_le(text + m1.offset + 51);
    const std::int32_t disp2 = read_i32_le(text + m2.offset + 72);
    const std::int64_t rva1 =
        static_cast<std::int64_t>(text_rva) + static_cast<std::int64_t>(m1.offset + 55) + disp1;
    const std::int64_t rva2 =
        static_cast<std::int64_t>(text_rva) + static_cast<std::int64_t>(m2.offset + 76) + disp2;
    if (rva1 <= 0 || rva1 != rva2)
        return out;

    out.ok = true;
    out.team_fn_offset = m1.offset;
    out.entity_fn_offset = m2.offset;
    out.team_field_offset = team_off_1;
    out.team_cvar_ref_rva = static_cast<std::uint32_t>(rva1);
    out.entity_cvar_ref_rva = static_cast<std::uint32_t>(rva2);
    return out;
}

}  // namespace dolly::team_colors
