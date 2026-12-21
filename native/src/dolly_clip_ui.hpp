#pragma once
#include "dolly_overlay_panel.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rail_kit.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace dolly::clip_ui {
using Clips = SandboxUiState::Clips;
inline constexpr const char* kNoRootMotionNote =
    "Stationary clip - use Move keys to travel.";
void favorites_sync(Clips& clips, const std::string& dir);
void toggle_favorite(Clips& clips, std::uint32_t id);
bool send(RailDesignState& d, unsigned selected_index, std::uint32_t id, float time, float speed,
          bool loop, bool in_place, bool paused, bool merge);
void star(ImDrawList* dl, ImVec2 centre, float radius, ImU32 colour, bool filled,
          float thickness);
// `text` cut at whole UTF-8 code points to fit `width_design` in `role`.
std::string fit(std::string_view text, float width_design,
                rail_kit::Role role = rail_kit::Role::Small);
bool chain(RailDesignState& d, unsigned selected_index, std::uint32_t uid, std::uint32_t id,
           float speed, bool loop, bool in_place);
std::size_t chain_count(std::uint32_t uid);
int active_strip(const anim::Timeline& timeline, std::uint32_t uid);
bool edit_strip(RailDesignState& d, const anim::Strip& strip, int index, bool loop,
                bool in_place, float speed);
std::string chain_tooltip(const RailDesignState& d, std::uint32_t uid);
void note_applied(Clips& clips, std::uint32_t uid, std::uint32_t id, double now);
}
