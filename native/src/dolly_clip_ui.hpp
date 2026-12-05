#pragma once
// Pieces the Rig drawer's inline Clips page and the Browse clips popup share
// (both defined in dolly_rail_drawers.cpp): one favorites file, one way to send
// a clip, the gold star and whole-glyph text fitting.
#include "dolly_overlay_panel.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rail_kit.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace dolly::clip_ui {
using Clips = SandboxUiState::Clips;
// The calm dim note shown when "In place" is off on a clip that bakes no
// root motion (the Rig drawer, Browse clips and a strip's menu).
inline constexpr const char* kNoRootMotionNote =
    "No baked root motion in this clip \xE2\x80\x94 use Move keys to travel.";
// clip_favorites.txt in the scene cache folder `dir` (loads once per folder).
void favorites_sync(Clips& clips, const std::string& dir);
void toggle_favorite(Clips& clips, std::uint32_t id);
// One SceneSandboxRigClip (action 173): a single undo step unless `merge`.
bool send(RailDesignState& d, unsigned selected_index, std::uint32_t id, float time, float speed,
          bool loop, bool in_place, bool paused, bool merge);
// The five-point favorite star.
void star(ImDrawList* dl, ImVec2 centre, float radius, ImU32 colour, bool filled,
          float thickness);
// `text` cut at whole UTF-8 code points to fit `width_design` in `role`.
std::string fit(std::string_view text, float width_design,
                rail_kit::Role role = rail_kit::Role::Small);
// + Chain (SceneAnimClip op 3, defined in dolly_anim_panel.cpp): clip `id`
// at the Anim playhead (after the chain under it with the dock's default
// blend, or right at the playhead in a gap), as one undo step. A character
// with no strip first turns its playing clip into a strip at the playhead
// (the editor stops that clip in the same step).
bool chain(RailDesignState& d, unsigned selected_index, std::uint32_t uid, std::uint32_t id,
           float speed, bool loop, bool in_place);
// The clip strips character `uid` holds on the Anim timeline.
std::size_t chain_count(std::uint32_t uid);
// The strip of `uid` the Rig drawer and Browse clips edit while the Anim
// timeline drives the character: the dominant strip under the playhead, else
// the nearest one that started before it (or the first). -1 with no strip.
int active_strip(const anim::Timeline& timeline, std::uint32_t uid);
// SceneAnimClip op 1 on strip `index`: new Loop / In place / Speed, its start,
// length and trim kept (one undo step).
bool edit_strip(RailDesignState& d, const anim::Strip& strip, int index, bool loop,
                bool in_place, float speed);
// "Adds ... (3 clips in chain)." for the + Chain tooltips.
std::string chain_tooltip(const RailDesignState& d, std::uint32_t uid);
// The inline page's optimistic apply, so its header and list follow an apply
// made from the popup.
void note_applied(Clips& clips, std::uint32_t uid, std::uint32_t id, double now);
}  // namespace dolly::clip_ui
