#pragma once
#include "dolly_editor.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox.hpp"
#include "imgui.h"
#include <cstdint>

namespace dolly {
struct RailDesignState;

enum class KeyMark : int { None = 0, Animated, Keyed };
inline constexpr double kKeyNear = 0.02;
struct KeyState {
    KeyMark mark = KeyMark::None;
    int index = -1;
    double time = 0.0;
    double key_time = 0.0;
    std::uint32_t layer_uid = 0;
    std::uint32_t layer_id = 0;
    std::uint32_t layer_key_id = 0;
    char layer_name[32]{};
};
double anim_panel_time() noexcept;
KeyState pose_key_state(std::uint32_t uid, bool cloth_only) noexcept;
KeyState move_key_state(std::uint32_t uid) noexcept;
bool key_diamond(RailDesignState& d, const char* id, const KeyState& key, EditorAction action,
                 unsigned selected_index, ImVec4& rect, float height = 18, bool cloth = false);
const rig::Pose* anim_shown_pose(std::uint32_t uid, const rig::Pose* published,
                                 rig::Pose& keyed) noexcept;
const scene_sandbox::Item* anim_shown_item(const scene_sandbox::Item* item,
                                           scene_sandbox::Item& shown) noexcept;
// Before a keyable left-panel edit: when the Anim clock has moved off the
// editor's playhead (a replay or Play advanced it), commit the clock as the
// playhead first, so the auto-key lands where the viewport is.
void anim_sync_playhead(EditorAction action) noexcept;

}
