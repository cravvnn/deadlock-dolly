#include "dolly_team_colors.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
void require(bool condition, const char* msg) {
    if (!condition) {
        std::fprintf(stderr, "team_colors_tests FAILED: %s\n", msg);
        std::exit(1);
    }
}
void write_u32(std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v) {
    std::memcpy(buf.data() + off, &v, sizeof(v));
}
void write_i32(std::vector<std::uint8_t>& buf, std::size_t off, std::int32_t v) {
    std::memcpy(buf.data() + off, &v, sizeof(v));
}
}  // namespace

int main() {
    using namespace dolly::team_colors;

    // 1. Pure POV team-color mapping.
    require(classify_pov_team_color(2, 2) == kColorTypeFriendly, "Amber observing Amber -> Ally-Green");
    require(classify_pov_team_color(3, 2) == kColorTypeEnemy, "Amber observing Sapphire -> Enemy-Red");
    require(classify_pov_team_color(3, 3) == kColorTypeFriendly, "Sapphire observing Sapphire -> Ally-Green");
    require(classify_pov_team_color(2, 3) == kColorTypeEnemy, "Sapphire observing Amber -> Enemy-Red");
    // Neutral, spectator, invalid, or disabled always fall through (0).
    require(classify_pov_team_color(0, 2) == 0, "team 0 falls through");
    require(classify_pov_team_color(1, 2) == 0, "spectator team 1 falls through");
    require(classify_pov_team_color(4, 2) == 0, "neutral team 4 falls through");
    require(classify_pov_team_color(2, 0) == 0, "disabled observer (0) falls through");
    require(classify_pov_team_color(2, 1) == 0, "spectator observer (1) falls through");

    // 2. Pattern discovery against a synthetic .text section matching build 6965 shape.
    constexpr std::uint32_t kTextRva = 0x1000;
    constexpr std::uint32_t kCvarSlotRva = 0x3B4D8C8;
    constexpr std::uint32_t kTeamOff = 0x3EF;
    std::vector<std::uint8_t> text(0x400, 0xCC);

    // Emit GetTeamColorType at offset 0x40
    const std::uint8_t fn1[] = {
        0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xD9, 0xF7, 0xC1, 0xFB, 0xFF, 0xFF, 0xFF, 0x74, 0x7D,
        0x33, 0xC9, 0xE8, 0x19, 0xB7, 0xE1, 0x00, 0x48, 0x85, 0xC0, 0x75, 0x04, 0x33, 0xC9, 0xEB, 0x1D,
        0x0F, 0xB6, 0x88, 0x00, 0x00, 0x00, 0x00, 0x83, 0xF9, 0x01, 0x74, 0x11, 0x85, 0xC9, 0x74, 0x0D,
        0x48, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00, 0x80, 0x78, 0x58, 0x00, 0x74, 0x20, 0x83, 0xFB, 0x02,
        0x75, 0x0B, 0xB8, 0x04, 0x00, 0x00, 0x00,
    };
    std::memcpy(text.data() + 0x40, fn1, sizeof(fn1));
    write_u32(text, 0x40 + 35, kTeamOff);
    write_i32(text, 0x40 + 51, static_cast<std::int32_t>(kCvarSlotRva - (kTextRva + 0x40 + 55)));

    // Emit GetEntityTeamColorType at offset 0x120
    const std::uint8_t fn2[] = {
        0x48, 0x83, 0xEC, 0x28, 0x48, 0x85, 0xC9, 0x75, 0x07, 0x33, 0xC0, 0x48, 0x83, 0xC4, 0x28, 0xC3,
        0x48, 0x89, 0x5C, 0x24, 0x20, 0x0F, 0xB6, 0x99, 0x00, 0x00, 0x00, 0x00, 0xF6, 0xC3, 0xFB, 0x0F,
        0x84, 0x8D, 0x00, 0x00, 0x00, 0x33, 0xC9, 0xE8, 0x64, 0xB6, 0xE1, 0x00, 0x48, 0x85, 0xC0, 0x75,
        0x04, 0x33, 0xC9, 0xEB, 0x1D, 0x0F, 0xB6, 0x88, 0x00, 0x00, 0x00, 0x00, 0x83, 0xF9, 0x01, 0x74,
        0x11, 0x85, 0xC9, 0x74, 0x0D, 0x48, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00, 0x80, 0x78, 0x58, 0x00,
        0x74, 0x28, 0x80, 0xFB, 0x02,
    };
    std::memcpy(text.data() + 0x120, fn2, sizeof(fn2));
    write_u32(text, 0x120 + 24, kTeamOff);
    write_u32(text, 0x120 + 56, kTeamOff);
    write_i32(text, 0x120 + 72, static_cast<std::int32_t>(kCvarSlotRva - (kTextRva + 0x120 + 76)));

    const auto found = discover_in_text(text.data(), text.size(), kTextRva);
    require(found.ok, "discover_in_text should succeed on unique matching functions");
    require(found.team_fn_offset == 0x40, "team_fn_offset mismatch");
    require(found.entity_fn_offset == 0x120, "entity_fn_offset mismatch");
    require(found.team_field_offset == kTeamOff, "team_field_offset mismatch");
    require(found.team_cvar_ref_rva == kCvarSlotRva, "team_cvar_ref_rva mismatch");

    // 3. Fail-closed on mismatched ConVar slot.
    auto bad_cvar = text;
    write_i32(bad_cvar, 0x120 + 72, static_cast<std::int32_t>((kCvarSlotRva + 8) - (kTextRva + 0x120 + 76)));
    require(!discover_in_text(bad_cvar.data(), bad_cvar.size(), kTextRva).ok,
            "mismatched cvar slot must fail closed");

    // 4. Fail-closed on mismatched team offset.
    auto bad_off = text;
    write_u32(bad_off, 0x120 + 24, 0x3F0);
    require(!discover_in_text(bad_off.data(), bad_off.size(), kTextRva).ok,
            "mismatched team field offset must fail closed");

    // 5. Fail-closed on ambiguous duplicate match.
    auto dup = text;
    std::memcpy(dup.data() + 0x260, dup.data() + 0x40, sizeof(fn1));
    require(!discover_in_text(dup.data(), dup.size(), kTextRva).ok,
            "duplicate pattern match must fail closed");

    std::puts("team_colors_tests: PASSED");
    return 0;
}
