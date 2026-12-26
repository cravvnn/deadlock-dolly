// CTest for Drop 2 C3-4 DLYKFD01 Clean Kill-Feed & Projectile Follow wire contract.

#include "dolly_killfeed_wire.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace {

void require(bool cond, const char* msg) {
    if (!cond)
        throw std::runtime_error(msg);
}

}  // namespace

int main() {
    killfeed_wire::Wire w{};
    std::memcpy(w.magic, killfeed_wire::kMagic, 8);
    w.sequence = 4;
    w.abi = killfeed_wire::kAbi;
    w.flags = killfeed_wire::kFlagEnabled | killfeed_wire::kFlagShowPortraits |
              killfeed_wire::kFlagTeamColors | killfeed_wire::kFlagProjectileFollow |
              killfeed_wire::kFlagTruePovActive;
    w.target_player = 7;
    w.filter_mode = killfeed_wire::kFilterFollowedHero;
    w.target_team = killfeed_wire::kTeamAmber;
    w.corner = killfeed_wire::kCornerBottomLeft;
    w.max_rows = 6;
    w.duration_s = 7.0f;
    w.fade_s = 0.75f;
    w.scale = 1.2f;
    w.proj_behind = 160.0f;
    w.proj_height = 45.0f;
    w.proj_return_s = 0.8f;
    w.proj_target = 1024;
    w.player_teams[0] = killfeed_wire::kTeamAmber;
    w.player_teams[1] = killfeed_wire::kTeamSapphire;
    w.followed_userid = 7;
    w.followed_team = killfeed_wire::kTeamAmber;

    const auto dec = killfeed_wire::decode(w);
    require(dec.has_value(), "Valid DLYKFD01 failed decode");
    require(dec->enabled() && dec->show_portraits() && dec->team_colors(), "Flags mismatch");
    require(dec->projectile_follow() && dec->true_pov_active(), "Projectile/POV flags mismatch");
    require(dec->filter_mode == killfeed_wire::kFilterFollowedHero, "Filter mode mismatch");
    require(dec->corner == killfeed_wire::kCornerBottomLeft, "Corner mismatch");
    require(dec->max_rows == 6, "Max rows mismatch");
    require(dec->player_teams[0] == 2 && dec->player_teams[1] == 3, "player_teams mismatch");
    require(dec->followed_userid == 7 && dec->followed_team == 2, "followed hero mismatch");

    // Odd seqlock rejected.
    w.sequence = 5;
    require(!killfeed_wire::decode(w).has_value(), "Odd seqlock must be rejected");
    w.sequence = 4;

    // Invalid filter rejected.
    w.filter_mode = 99;
    require(!killfeed_wire::decode(w).has_value(), "Out-of-range filter_mode must be rejected");
    w.filter_mode = killfeed_wire::kFilterAll;

    // Unknown flag bits rejected.
    w.flags = 0x1000u;
    require(!killfeed_wire::decode(w).has_value(), "Unknown flag bits must be rejected");
    w.flags = killfeed_wire::kFlagEnabled;

    // NaN float rejected.
    w.duration_s = std::nanf("");
    require(!killfeed_wire::decode(w).has_value(), "NaN float must be rejected");

    std::puts("killfeed_wire_tests: PASSED");
    return 0;
}
