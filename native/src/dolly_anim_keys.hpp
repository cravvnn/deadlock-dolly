#pragma once
// Anim keys in the left panel: the key diamonds beside the Rig drawer's
// sections and the Scene inspector's headers, and the live-evaluated pose /
// item the drawers show at the Anim clock. Implemented in
// dolly_anim_panel.cpp; kept free of the rail kit so tests can include it.
#include "dolly_editor.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox.hpp"
#include "imgui.h"
#include <cstdint>

namespace dolly {
struct RailDesignState;

// ----- Anim keys in the left panel (dolly_anim_panel.cpp) ---------------------
// A key diamond beside a Rig section or a Scene inspector header: muted outline when the
// object has no key of that kind, blue when it is animated elsewhere and
// gold when a key sits within kKeyNear of the Anim clock.
enum class KeyMark : int { None = 0, Animated, Keyed };
inline constexpr double kKeyNear = 0.02;
struct KeyState {
    KeyMark mark = KeyMark::None;
    int index = -1;         // the gold key's index in the timeline's poses / moves
    double time = 0.0;      // the Anim clock the panel shows
    double key_time = 0.0;  // the matched gold key's own timestamp
};
// The Anim clock the left panel evaluates at: the clock while the timeline
// has tracks, else its published playhead (0 with no timeline).
double anim_panel_time() noexcept;
// Pose keys of `uid` (`cloth_only`: the keys that carry cloth) and move keys.
KeyState pose_key_state(std::uint32_t uid, bool cloth_only) noexcept;
KeyState move_key_state(std::uint32_t uid) noexcept;
// The 14 px diamond in the current row (`height` its row). A click on a muted
// or blue diamond keys the object at the clock (`action` SceneAnimPoseKey /
// SceneAnimMoveKey on `selected_index`; `cloth` also keys the cloth); a click
// on a gold one removes that key (one Undo step). True when it sent.
bool key_diamond(RailDesignState& d, const char* id, const KeyState& key, EditorAction action,
                 unsigned selected_index, ImVec4& rect, float height = 18, bool cloth = false);
// What the viewport shows at the Anim clock: the published pose with the
// timeline's interpolated pose layers and keyed cloth (`keyed` holds it), and
// a placed item with its move keys applied (`shown` holds it). Either returns
// its input when the object has no key.
const rig::Pose* anim_shown_pose(std::uint32_t uid, const rig::Pose* published,
                                 rig::Pose& keyed) noexcept;
const scene_sandbox::Item* anim_shown_item(const scene_sandbox::Item* item,
                                           scene_sandbox::Item& shown) noexcept;
// Before a keyable left-panel edit: when the Anim clock has moved off the
// editor's playhead (a replay or Play advanced it), commit the clock as the
// playhead first, so the auto-key lands where the viewport is.
void anim_sync_playhead(EditorAction action) noexcept;

}  // namespace dolly
