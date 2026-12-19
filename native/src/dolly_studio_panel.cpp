// Unified Studio overlay (UX1-UX4) in Kara's design language.
//
// The top of the screen stays open sky. Every surface here is the dock's own
// glass (bg/surface, Kara's replay-bar texture, the dock's 1 px edge), every
// label is a rail_kit font role, every control is a rail_kit widget or a
// vector icon stroked like the rail icons:
//   - left column: the + Library shelf (Kara's asset browser, at its real
//     378 px width) above the Scene Outliner; both hug their content;
//   - right edge: empty until an object is selected, then one inspector card
//     (name, kind, Drop, deselect, Object | Rig) that hugs Kara's inspector;
//   - a tool strip docked on the dock's top edge, Kara's drawers popping
//     upward from it, the 40 px Whisper Bar and the Quick Search palette.
#include "dolly_lite.hpp"
#include "dolly_overlay_panel.hpp"
#include "dolly_anim_timeline.hpp"
#include "dolly_rail_design.hpp"
#include "dolly_rail_fields.hpp"
#include "dolly_rail_icons.h"
#include "dolly_rail_kit.hpp"
#include "dolly_rail_theme.hpp"
#include "dolly_reshade.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_sandbox_catalog.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_studio_kit.hpp"
#include "dolly_video.hpp"
#include "imgui_internal.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace dolly {
namespace {
namespace k = rail_kit;
namespace f = rail_fields;
namespace t = rail_theme;
namespace ss = scene_sandbox;
namespace sr = scene_sandbox_runtime;
namespace sc = sandbox_catalog;

std::string normalize_model_key(std::string_view model) {
    std::string key;
    key.reserve(model.size());
    for (unsigned char ch : model) {
        if (ch == '\\')
            key.push_back('/');
        else
            key.push_back(char(std::tolower(ch)));
    }
    if (key.size() > 2 && key[key.size() - 2] == '_' && key.back() == 'c')
        key.resize(key.size() - 2);
    return key;
}

// O(1) model -> thumbnail SRV lookup for heroes and props in Outliner rows and
// the Selected inspector header. Rebuilds its map only when the catalog reloads.
ID3D11ShaderResourceView* find_item_thumbnail(RailDesignState& d, SandboxUiState& sandbox,
                                              const ss::Item& item) {
    if (item.is_light || item.plume() || item.fog_volume() || !item.model[0])
        return nullptr;
    const std::string& cache_dir = sandbox.catalog_cache.cache_dir();
    if (cache_dir.empty())
        return nullptr;
    const sc::Catalog& catalog = sandbox.catalog_cache.catalog();
    if (!catalog.loaded || catalog.rows.empty())
        return nullptr;
    static std::uint64_t cached_gen = ~0ull;
    static std::size_t cached_count = 0;
    static std::unordered_map<std::string, std::size_t> model_to_row;
    const std::uint64_t gen = sandbox.catalog_cache.generation();
    if (cached_gen != gen || cached_count != catalog.rows.size()) {
        model_to_row.clear();
        model_to_row.reserve(catalog.rows.size());
        for (std::size_t i = 0; i < catalog.rows.size(); ++i) {
            if (!catalog.rows[i].model.empty())
                model_to_row.emplace(normalize_model_key(catalog.rows[i].model), i);
        }
        cached_gen = gen;
        cached_count = catalog.rows.size();
    }
    const auto it = model_to_row.find(normalize_model_key(item.model));
    if (it == model_to_row.end() || it->second >= catalog.rows.size())
        return nullptr;
    const sc::Row& row = catalog.rows[it->second];
    if (row.thumb.empty())
        return nullptr;
    ID3D11ShaderResourceView* tex = sc::textures::find(cache_dir, row.thumb);
    if (!tex && sc::textures::request_missing(cache_dir, row.thumb))
        d.send(EditorAction::SceneSandboxRequestThumbnail, double(row.id));
    return tex;
}

// ---- outliner parenting ----------------------------------------------------------------------
bool send_studio_attach(RailDesignState& d, const SceneSandboxConfig& scene, unsigned scene_count,
                        const rig::PoseConfig* poses, unsigned child_idx, unsigned parent_idx) {
    if (child_idx >= scene_count || parent_idx >= scene_count || child_idx == parent_idx)
        return false;
    const ss::Item& child = scene.items[child_idx];
    const ss::Item& parent = scene.items[parent_idx];
    // Reject attaching an ancestor onto one of its own descendants (prevents cycles).
    if (poses) {
        std::uint32_t walk = parent.uid;
        for (unsigned step = 0; step < scene_count; ++step) {
            if (walk == child.uid)
                return false;
            const rig::Pose* p = poses->find(walk);
            if (!p || !p->attach.active())
                break;
            walk = p->attach.parent;
        }
    }
    rig::AttachRequest req{};
    req.index = child_idx;
    req.op = rig::kAttachOpAttach;
    req.parent = parent_idx;
    req.target = parent.rig() ? std::uint32_t(rig::AttachPoint::HandR)
                              : std::uint32_t(rig::AttachPoint::Pelvis);
    rig::BoneTransform parent_frame{};
    parent_frame.rotation = {0.0f, 0.0f, 0.0f, 1.0f};
    bool has_frame = false;
    if (parent.rig()) {
        if (const auto info = sr::rig_info(parent.uid)) {
            rig::PropAttach probe{};
            probe.parent = parent.uid;
            probe.point = rig::AttachPoint::HandR;
            has_frame = rig::resolve_attach_frame(probe, info->names, info->bone_frames,
                                                  info->attach_frames, info->attach_valid,
                                                  parent_frame);
        }
    }
    if (!has_frame)
        has_frame = sandbox_object_world_frame(scene, scene_count, poses, parent.uid, parent_frame);
    double world[7]{child.position[0], child.position[1], child.position[2], child.angles[0],
                    child.angles[1],   child.angles[2],   child.scale};
    rig::BoneTransform old_frame{};
    if (sandbox_held_frame(scene, scene_count, poses, child.uid, old_frame)) {
        double w[7]{};
        if (rig::attached_pose_to_world(old_frame, world, w))
            for (int i = 0; i < 7; ++i)
                world[i] = w[i];
    }
    double local[7]{0, 0, 0, 0, 0, 0, child.scale};
    if (has_frame)
        rig::attached_pose_to_local(parent_frame, world, local, double(ss::kScaleMin),
                                    double(ss::kScaleMax));
    CameraPose p{};
    for (int i = 0; i < 7; ++i)
        p[std::size_t(i)] = local[i];
    return d.send(EditorAction::SceneSandboxAttach, rig::encode_attach_request(req), &p);
}

bool send_studio_detach(RailDesignState& d, const SceneSandboxConfig& scene, unsigned scene_count,
                        const rig::PoseConfig* poses, unsigned child_idx) {
    if (child_idx >= scene_count)
        return false;
    const ss::Item& child = scene.items[child_idx];
    double local[7]{child.position[0], child.position[1], child.position[2], child.angles[0],
                    child.angles[1],   child.angles[2],   child.scale};
    double world[7]{local[0], local[1], local[2], local[3], local[4], local[5], local[6]};
    rig::BoneTransform old_frame{};
    if (sandbox_held_frame(scene, scene_count, poses, child.uid, old_frame))
        rig::attached_pose_to_world(old_frame, local, world);
    rig::AttachRequest req{};
    req.index = child_idx;
    req.op = rig::kAttachOpDetach;
    CameraPose p{};
    for (int i = 0; i < 7; ++i)
        p[std::size_t(i)] = world[i];
    p[6] = std::clamp(p[6], double(ss::kScaleMin), double(ss::kScaleMax));
    return d.send(EditorAction::SceneSandboxAttach, rig::encode_attach_request(req), &p);
}

// The Kara drawers the Studio opens upward (rail tab ids; 6 is Weather).
struct Tool {
    int tab;
    Ico glyph;
    const char* label;
    const char* tip;
    bool replay_only;
};
constexpr Tool kTools[] = {
    {0, Ico::Camera, "Camera", "Camera: stage and shot, cinematography, free camera.", false},
    {1, Ico::Follow, "Follow", "Follow a player (Replay).", true},
    {2, Ico::Bone, "Bone", "Bone camera: ride a hero's bone for a set duration.", false},
    {3, Ico::Look, "Look", "Look: depth of field, particles and scene appearance.", false},
    {6, Ico::Weather, "Weather", "Weather: wind, precipitation, ground and haze, sky, lens.",
     false},
    {4, Ico::Export, "Export", "Export: video, capture layers, stills and camera files.", false},
    {5, Ico::Campaths, "Campaths", "Campaths: saved camera keyframes (Replay).", true},
};
const Tool* tool_for(int tab) noexcept {
    for (const Tool& tool : kTools)
        if (tool.tab == tab)
            return &tool;
    return nullptr;
}

}  // namespace

// A3: Studio card height uses a critically-damped Spring (omega 19.5, dt
// clamped, zero overshoot), opening smoothly from 0 on first show when motion
// is enabled and snapping under reduced motion.
float OverlayPanel::studio_card_height(int slot, float target) {
    if (slot < 0 || slot >= 3)
        return target;
    float& height = studio_card_h_[slot];
    if (!rail_design_) {
        height = target;
        return height;
    }
    auto& sp = rail_design_->studio_card_spring[slot];
    if (reduced_motion_) {
        sp.snap(target);
        height = target;
        return height;
    }
    if (height <= 0.0f) {
        // Card just opened: start smoothly from 0 (or header height) instead of snapping.
        sp.snap(0.0f);
    }
    sp.set(target);
    sp.step(ImGui::GetIO().DeltaTime, 19.5f, false, true, 0.5f, 2.0f);
    height = std::max(1.0f, sp.value);
    return height;
}

// One of Kara's drawer bodies inside a Studio card at its real column width.
// It draws straight into the card (clipped to `view_height`) and only gets a
// scroller, in its own lane to the right of the full-width rows, when the
// viewport cannot hold it. `draw(origin)` lays the body out and leaves its
// height in RailDesignState::used_height (design px), which is returned.
template <class Draw>
float OverlayPanel::studio_embed_body(const char* id, ImVec2 at, float width, float view_height,
                                      bool scroll, Draw&& draw) {
    auto& d = *rail_design_;
    const float s = panel_scale;
    at = ImVec2(std::round(at.x), std::round(at.y));
    view_height = std::max(1.0f, view_height);
    // Always host the body inside the same child window so toggling scroll
    // (when a disclosure like Legs or Transform & layers expands past the
    // viewport) never swaps ImGui's ID stack or drops hover/click state.
    const float lane = 8.0f * s + ImGui::GetStyle().ScrollbarSize;
    const float child_w = scroll ? (width * s + lane) : (width * s + 4.0f * s);
    const ImGuiWindowFlags child_flags =
        ImGuiWindowFlags_NoBackground |
        (scroll ? ImGuiWindowFlags_None
                : (ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse));
    const bool reset_insp_scroll =
        std::strcmp(id, "##studio-insp-scroll") == 0 && d.sandbox.pose_section_scroll_reset;
    if (reset_insp_scroll)
        d.sandbox.pose_section_scroll_reset = false;
    if (!scroll || reset_insp_scroll)
        ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));
    ImGui::SetCursorScreenPos(at);
    ImGui::BeginChild(id, ImVec2(child_w, view_height), ImGuiChildFlags_None, child_flags);
    draw(ImGui::GetCursorScreenPos());
    const float used = d.used_height;
    ImGui::SetCursorPosY(used * s);
    ImGui::Dummy(ImVec2(1, 1));
    ImGui::EndChild();
    return used;
}

void OverlayPanel::handle_studio_hotkeys(const EditorSnapshot& state) {
    auto& io = ImGui::GetIO();
    studio_keys_mask_ = 0;
    if (!state.enabled || !state.focused || rail_picker_mode_)
        return;
    const bool typing = io.WantTextInput || ImGui::IsAnyItemActive();
    const bool popup_open = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    const bool panel_ready =
        state.owner == EditorOwner::Panel && !sandbox_interaction_active() && !popup_open;

    // Publish active Scene Studio shortcut bits so the editor hook yields them
    // to ImGui instead of also firing Replay shortcuts underneath. Keep a
    // modal's own toggle key yielded while it is open so pressing it closes it.
    if (panel_ready && !typing) {
        if (studio_settings_open_) {
            studio_keys_mask_ = 1u << unsigned(SceneKey::Settings);
        } else if (studio_collab_open_) {
            studio_keys_mask_ = 0;
        } else if (studio_palette_open_) {
            studio_keys_mask_ = 1u << unsigned(SceneKey::Search);
        } else {
            // The FX filter key toggles its card (Stage) or the FX drawer (Classic).
            std::uint32_t mask = (1u << unsigned(SceneKey::Outliner)) |
                                 (1u << unsigned(SceneKey::Search)) |
                                 (1u << unsigned(SceneKey::Settings)) |
                                 (1u << unsigned(SceneKey::FxFilter));
            if (!state.stage)
                mask |= (1u << unsigned(SceneKey::StudioLayout));
            if (!curve_fullscreen_)
                mask |= (1u << unsigned(SceneKey::Whisper));
            if (rail_design_ && rail_design_->sandbox.selected != ~0u)
                mask |= (1u << unsigned(SceneKey::Drop));
            studio_keys_mask_ = mask;
        }
    }
    // B-12 replay loop chords ([, ], Shift+L, Alt+L, M by default; rebindable in
    // Controls -> Replay). Replay only, never over the Anim dock (it keeps its
    // own [ ] M) or the Curves dock, Quick Search or Settings, and never while a
    // shot plays or a recording holds the cameras. While live they are yielded
    // so a replay shortcut on the same chord does not also fire.
    const auto loop_ws = state.stage ? nullptr : editor_demo_workspace_snapshot();
    const bool loop_keys_live =
        panel_ready && !typing && !state.stage && loop_ws && loop_ws->available() &&
        !anim_view_ && !curve_view_ && !studio_palette_open_ && !studio_settings_open_ &&
        !studio_collab_open_ && !state.playing &&
        !editor_recording_locks_cameras(editor_recording_status().state);
    if (loop_keys_live)
        for (unsigned i = 0; i < kReplayKeyCount; ++i)
            studio_keys_mask_ |= replay_key_mask_bit(ReplayKey(i));

    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) &&
        escape_handled_frame_ != ImGui::GetFrameCount()) {
        if (studio_settings_open_) {
            studio_settings_open_ = false;
            return;
        }
        if (studio_fx_filter_open_) {
            studio_fx_filter_open_ = false;
            return;
        }
        if (studio_collab_open_) {
            // Esc on the inline settings page returns to the list first.
            if (studio_collab_view_ == 1)
                set_studio_collab_view(0);
            else
                studio_collab_open_ = false;
            return;
        }
        if (studio_palette_open_) {
            studio_palette_open_ = false;
            return;
        }
        if (studio_drawer_tab_ >= 0) {
            studio_drawer_tab_ = -1;
            return;
        }
    }

    // In-Game Settings modal (default: Ctrl+,; rebindable in Controls -> Scene Builder).
    const EditorBinding settings_binding = editor_scene_key(SceneKey::Settings);
    const bool settings_allowed =
        panel_ready && (!typing || (studio_settings_open_ && settings_binding.modifiers != 0));
    if (settings_allowed && scene_chord_pressed(SceneKey::Settings, false)) {
        studio_settings_open_ = !studio_settings_open_;
        studio_settings_focus_ = true;
        if (studio_settings_open_)
            studio_palette_open_ = studio_collab_open_ = studio_fx_filter_open_ = false;
        return;
    }

    // Quick Search / Command Palette (default: plain K; rebindable in Controls -> Scene Builder).
    // Plain-letter bindings only trigger when not typing so K can still be typed inside inputs;
    // modifier chords (like Ctrl+K) can also close an open palette.
    const EditorBinding search_binding = editor_scene_key(SceneKey::Search);
    const bool search_allowed =
        panel_ready && (!typing || (studio_palette_open_ && search_binding.modifiers != 0));
    if (search_allowed && scene_chord_pressed(SceneKey::Search, false)) {
        studio_palette_open_ = !studio_palette_open_;
        studio_palette_focus_ = true;
        studio_palette_cursor_ = 0;
        if (studio_palette_open_) {
            studio_settings_open_ = studio_collab_open_ = studio_fx_filter_open_ = false;
            studio_palette_query_[0] = '\0';
        }
        return;
    }

    // Live FX filter (default: plain V; rebindable in Controls -> Scene Builder): the
    // pop-out card in Unified Studio, the FX drawer on Kara's Classic rail.
    if (panel_ready && !typing && !studio_palette_open_ && !studio_settings_open_ &&
        !studio_collab_open_ && scene_chord_pressed(SceneKey::FxFilter, false)) {
        if (studio_layout_active(state)) {
            set_studio_fx_filter_open(!studio_fx_filter_open_);
        } else if (rail_stage_layout() && rail_selected_ == int(kRailTabFx)) {
            rail_selected_ = -1;
        } else {
            open_rail_fx_drawer();
        }
        return;
    }

    // Replay loop region and bookmarks: [ / ] mark the tick the transport
    // shows, Shift+L toggles, Alt+L clears, M adds a bookmark.
    if (loop_keys_live && rail_design_) {
        auto& d = *rail_design_;
        const double tick = double(replay_loop_cursor_tick(state));
        if (replay_chord_pressed(ReplayKey::LoopIn)) {
            d.send(EditorAction::SetLoopIn, tick);
            return;
        }
        if (replay_chord_pressed(ReplayKey::LoopOut)) {
            d.send(EditorAction::SetLoopOut, tick);
            return;
        }
        if (replay_chord_pressed(ReplayKey::LoopToggle)) {
            d.send(EditorAction::ToggleLoopRegion, 2.0);
            return;
        }
        if (replay_chord_pressed(ReplayKey::LoopClear)) {
            d.send(EditorAction::ClearLoopRegion, 0.0);
            return;
        }
        if (replay_chord_pressed(ReplayKey::AddMarker)) {
            CameraPose pose{}; // colour 0, the desktop's "Mark N" label
            d.send(EditorAction::SetDemoMarker, tick, &pose);
            return;
        }
    }

    if (!panel_ready || typing || studio_palette_open_ || studio_settings_open_ ||
        studio_collab_open_)
        return;

    // Toggle Scene drawer (default: O; rebindable).
    if (scene_chord_pressed(SceneKey::Outliner, false)) {
        if (studio_layout_active(state))
            studio_outliner_open_ = !studio_outliner_open_;
        else if (rail_mode_ == 1 && rail_selected_ == int(kRailTabScene))
            rail_selected_ = -1;
        else
            open_rail_tab(kRailTabScene, true);
    }
    // Toggle 40 px Whisper Bar <-> Full NLE Dock (default: T; rebindable).
    if (!curve_fullscreen_ && scene_chord_pressed(SceneKey::Whisper, false))
        anim_whisper_ = !anim_whisper_;
}

void OverlayPanel::draw_studio_overlay(const EditorSnapshot& state) {
    const SmallWindows small_windows;
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x;
    const float dh = io.DisplaySize.y;
    const bool is_replay = !state.stage;
    const float scrollbar = ImGui::GetStyle().ScrollbarSize;
    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse;

    // Clear all guard rects; each drawn Studio window populates its own slot.
    for (unsigned i = 0; i < kRailTabs; ++i) {
        rail_drawer_rects_[i] = ImVec4();
        rail_tab_rects_[i] = ImVec4();
    }
    for (auto& rect : studio_rects_)
        rect = ImVec4();
    if (!is_replay && (studio_drawer_tab_ == 1 || studio_drawer_tab_ == 5)) {
        studio_drawer_tab_ = -1;
    }
    if (studio_drawer_tab_ > 6)
        studio_drawer_tab_ = -1;

    const auto scene_ptr = editor_scene_sandbox_snapshot();
    const auto poses_ptr = editor_scene_rig_snapshot();
    const unsigned scene_count =
        scene_ptr ? std::min<unsigned>(scene_ptr->count, unsigned(ss::kMaxItems)) : 0u;
    if (sandbox.selected < scene_count) {
        const std::uint32_t uid = scene_ptr->items[sandbox.selected].uid;
        if (uid != studio_right_uid_) {
            studio_right_uid_ = uid;
            if (!scene_ptr->items[sandbox.selected].rig())
                studio_right_tab_ = 0;
        }
    } else {
        studio_right_uid_ = 0;
        studio_right_tab_ = 0;
    }
    if (!ImGui::IsDragDropActive())
        studio_drag_row_ = -1;
    // Swap... (the inspector) picks its model in the Library shelf.
    if (sandbox.swap_uid && !studio_library_open_)
        studio_library_open_ = true;
    auto close_library = [&] {
        studio_library_open_ = false;
        studio_card_h_[0] = 0.0f;
        sandbox.swap_index = ~0u;
        sandbox.swap_uid = 0;
    };
    auto open_library = [&] {
        studio_library_open_ = true;
        sandbox.page = 1;
        d.send(EditorAction::SceneSandboxActive, 1);
        d.send(EditorAction::SceneSandboxPrewarm, 0);
    };
    if (scene_ptr) {
        sandbox.catalog_cache.update(std::string_view(scene_ptr->cache_dir.data()),
                                     ImGui::GetTime());
        viewport_settings_load(sandbox, sandbox.catalog_cache.cache_dir());
    }
    unsigned multi_count = 0;
    for (unsigned i = 0; i < scene_count && i < 64u; ++i)
        if (sandbox.multi_select_mask & (1ull << i))
            ++multi_count;

    // ---- geometry ---------------------------------------------------------------------------
    // The dock where it sits right now (it can be dragged), and where it is
    // docked: the side columns end above the docked dock and never follow a
    // drag, exactly like Kara's left drawers.
    const bool curves_full = curve_view_ && curve_fullscreen_;
    const bool strip_on = !anim_whisper_ && !curves_full;
    const float strip_h = std::round(36.0f * s);
    studio_strip_reserve_ = strip_on ? strip_h : 0.0f;
    const float dock_h = docked_transport_height(state);
    const float dock_w = 1120.0f * s;
    const float dock_left = (dw - dock_w) * .5f;
    const float docked_top = dh - dock_h - 8.0f * s;
    const float top_room = std::max(0.0f, docked_top - studio_strip_reserve_);
    const float dock_x =
        std::trunc(dock_left + std::clamp(rail_bar_offset_.x, -std::max(0.0f, dock_left),
                                          std::max(0.0f, dock_left)));
    const float dock_y =
        std::trunc(docked_top + std::clamp(rail_bar_offset_.y, -top_room, 8.0f * s));
    const float margin = 10.0f * s;
    const float column_top = margin;
    const float column_bottom = std::max(column_top + 200.0f * s, docked_top - margin);
    const float avail = column_bottom - column_top;
    const float gap = 8.0f * s;

    bool hovered_studio = false;

    // ---- outliner rows (needed before the layout: the card hugs them) --------------------------
    struct Row {
        unsigned index;
        unsigned depth;
        bool attached;
    };
    std::vector<Row> rows;
    auto parent_of = [&](unsigned idx) -> int {
        if (!poses_ptr)
            return -1;
        const rig::Pose* p = poses_ptr->find(scene_ptr->items[idx].uid);
        if (!p || !p->attach.active())
            return -1;
        for (unsigned j = 0; j < scene_count; ++j)
            if (j != idx && scene_ptr->items[j].uid == p->attach.parent)
                return int(j);
        return -1;
    };
    if (studio_outliner_open_ && scene_count > 0) {
        std::vector<int> parents(scene_count, -1);
        std::vector<bool> keep(scene_count, false);
        const bool filtering = studio_outliner_filter_[0] != 0;
        for (unsigned i = 0; i < scene_count; ++i) {
            parents[i] = parent_of(i);
            keep[i] = !filtering ||
                      icontains(item_display_name(scene_ptr->items[i]), studio_outliner_filter_);
        }
        if (filtering) {
            // Keep ancestors of matching children so the tree never shows a dangling elbow.
            for (unsigned i = 0; i < scene_count; ++i) {
                if (!keep[i])
                    continue;
                int p = parents[i];
                for (unsigned step = 0; p >= 0 && step < scene_count; ++step) {
                    keep[std::size_t(p)] = true;
                    p = parents[std::size_t(p)];
                }
            }
        }
        std::vector<bool> visited(scene_count, false);
        auto emit = [&](auto& self, unsigned idx, unsigned depth) -> void {
            if (visited[idx])
                return;
            visited[idx] = true;
            if (!keep[idx])
                return;
            rows.push_back({idx, depth, parents[idx] >= 0});
            for (unsigned c = 0; c < scene_count; ++c)
                if (!visited[c] && parents[c] == int(idx))
                    self(self, c, depth + 1u);
        };
        for (unsigned i = 0; i < scene_count; ++i)
            if (parents[i] < 0)
                emit(emit, i, 0u);
        // Fallback pass: if a cycle exists, still surface every placed item.
        for (unsigned i = 0; i < scene_count; ++i)
            if (!visited[i])
                emit(emit, i, 0u);
    }
    const bool dragging_row = studio_drag_row_ >= 0;
    constexpr float kRowH = 28.0f, kRowGap = 2.0f;
    const float out_top_block = kHeader + 10.0f + 30.0f + 8.0f; // header, filter, gap
    const float out_multi = multi_count > 1u ? 28.0f : 0.0f;
    // The unparent drop zone swaps in over the footer in-place during a drag so
    // the card height never jumps or animates downward when picking up a row.
    const float out_zone = 0.0f;
    const float out_foot = 8.0f + 1.0f + 10.0f + 30.0f + 12.0f;
    const float out_fixed = (out_top_block + out_multi + out_zone + out_foot) * s;
    const float list_wanted =
        (rows.empty() ? 44.0f : float(rows.size()) * (kRowH + kRowGap) - kRowGap) * s;
    const float out_wanted = out_fixed + list_wanted;
    const float out_reserve =
        out_fixed + std::min(list_wanted, (3.0f * (kRowH + kRowGap) - kRowGap) * s);

    // ---- left column layout ---------------------------------------------------------------------
    const bool cards = !curves_full;
    const float lib_header = kHeader * s;
    const float lib_wanted = lib_header + (12.0f + studio_lib_body_ + kPad) * s;
    const float lib_floor = lib_header + 190.0f * s;
    float lib_target = lib_header;
    bool lib_scroll = false;
    if (studio_library_open_) {
        // Both open: the Outliner keeps room for its chrome and three rows,
        // the shelf never drops under its floor, and nothing is stretched.
        const float room = studio_outliner_open_
                               ? std::max(lib_floor, avail - gap - out_reserve)
                               : avail;
        lib_scroll = lib_wanted > room + .5f;
        lib_target = std::min(lib_wanted, room);
    }
    const float lane = 8.0f * s + scrollbar;
    const float left_w = std::round(
        studio_library_open_ ? (kBody + 2.0f * kPad) * s + (lib_scroll ? lane : 0.0f) : 300.0f * s);
    const float left_x = std::round(margin);
    const float lib_h = cards ? std::round(studio_card_height(0, lib_target)) : 0.0f;
    if (!cards)
        studio_card_h_[0] = 0.0f;

    // 1a. + Library shelf.
    if (cards) {
        ImGui::SetNextWindowPos(ImVec2(left_x, std::round(column_top)));
        ImGui::SetNextWindowSize(ImVec2(left_w, lib_h));
        ImGui::Begin("##studio-library", nullptr, flags);
        ImGui::SetWindowFontScale(font_scale);
        auto* dl = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetWindowPos();
        const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
        glass(dl, rail_background_, a, b, s, kRadius);
        hovered_studio |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        studio_rects_[0] = ImVec4(a.x, a.y, b.x, b.y);

        // The header is the shelf's title: accent + badge, Title, hint, chevron.
        const bool swapping = sandbox.swap_uid != 0;
        const Press header = press("##studio-lib-toggle", a, ImVec2(b.x - a.x, lib_header));
        if (header.hovered)
            dl->AddRectFilled(ImVec2(a.x + s, a.y + s), ImVec2(b.x - s, a.y + lib_header),
                              ImGui::GetColorU32(ImVec4(1, 1, 1, header.held ? .03f : .045f)),
                              (kRadius - 1.0f) * s,
                              studio_library_open_ ? ImDrawFlags_RoundCornersTop
                                                   : ImDrawFlags_RoundCornersAll);
        const ImVec2 badge_a(a.x + 12.0f * s, a.y + 9.0f * s);
        const ImVec2 badge_b(badge_a.x + 22.0f * s, badge_a.y + 22.0f * s);
        dl->AddRectFilled(badge_a, badge_b,
                          t::U32(header.hovered ? t::button_hover : t::button_default), 5.0f * s);
        icon(dl, Ico::Plus, ImVec2((badge_a.x + badge_b.x) * .5f, (badge_a.y + badge_b.y) * .5f),
             s, t::U32(t::text_primary), 15.0f);
        const float title_x = badge_b.x + 9.0f * s;
        k::PaintText(dl, k::Role::Title, "Library", ImVec2(title_x, a.y + 11.0f * s), 18,
                     t::U32(t::text_primary));
        const float title_w = std::ceil(k::TextWidth("Library", k::Role::Title)) * s;
        const char* hint = swapping               ? "Pick the model to swap in"
                           : studio_library_open_ ? (sandbox.source == 3
                                                         ? "Preview or + add at playhead"
                                                         : "Drag into world, or double-click")
                                                  : "Heroes, props, lights, audio";
        const float hint_x = title_x + title_w + 9.0f * s;
        const float hint_room = (b.x - 38.0f * s - hint_x) / s;
        k::PaintText(dl, k::Role::Small, fit_text(hint, hint_room, k::Role::Small).c_str(),
                     ImVec2(hint_x, a.y + 13.0f * s), 16, t::U32(t::text_muted));
        icon(dl, studio_library_open_ ? Ico::ChevronUp : Ico::ChevronDown,
             ImVec2(b.x - 22.0f * s, a.y + lib_header * .5f), s,
             t::U32(header.hovered ? t::text_primary : t::text_muted));
        if (header.clicked) {
            if (studio_library_open_)
                close_library();
            else
                open_library();
        }
        if (header.hovered)
            k::ShowTooltip(studio_library_open_
                               ? "Collapse the Library shelf."
                               : "Open the Library: stock heroes, props, lights, voicelines and SFX.");

        if (studio_library_open_ && lib_h > lib_header + 24.0f * s) {
            hairline(dl, a.x + s, b.x - s, a.y + lib_header, s);
            const float view_h = lib_h - lib_header - (12.0f + kPad) * s;
            const int previous_page = sandbox.page;
            sandbox.page = 1;
            studio_hide_scene_tabs_ = studio_hide_titles_ = studio_hide_footer_ = true;
            studio_inspector_only_ = false;
            // Stage Collab: a Viewer browses the shelf but places nothing.
            const auto lib_collab = editor_collab_snapshot();
            const bool lib_view_only = lib_collab && lib_collab->view_only();
            studio_lib_body_ = studio_embed_body(
                "##studio-lib-scroll", ImVec2(a.x + kPad * s, a.y + lib_header + 12.0f * s),
                kBody, view_h, lib_scroll, [&](ImVec2 origin) {
                    k::BeginRegion(origin, kBody);
                    f::Greyed viewer(lib_view_only);
                    draw_kara_drawer(state, 6, false);
                });
            studio_hide_scene_tabs_ = studio_hide_titles_ = studio_hide_footer_ = false;
            sandbox.page = previous_page;
        }
        ImGui::End();
    }

    // 1b. Scene Outliner: below the shelf, hugging its rows.
    const float out_top = std::round(column_top + lib_h + gap);
    const float out_room = column_bottom - out_top;
    const bool out_shown = cards && studio_outliner_open_ && out_room >= 150.0f * s;
    if (out_shown) {
        const float out_h = std::round(studio_card_height(1, std::min(out_wanted, out_room)));
        ImGui::SetNextWindowPos(ImVec2(left_x, out_top));
        ImGui::SetNextWindowSize(ImVec2(left_w, out_h));
        ImGui::Begin("##studio-outliner", nullptr, flags);
        ImGui::SetWindowFontScale(font_scale);
        auto* dl = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetWindowPos();
        const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
        glass(dl, rail_background_, a, b, s, kRadius);
        hovered_studio |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        studio_rects_[1] = ImVec4(a.x, a.y, b.x, b.y);
        const float pad = 12.0f * s;

        // Header: Title, N/64 badge, close.
        k::PaintText(dl, k::Role::Title, "Scene Outliner", ImVec2(a.x + kPad * s, a.y + 11.0f * s),
                     18, t::U32(t::text_primary));
        char quota[24];
        std::snprintf(quota, sizeof(quota), "%u/%u", scene_count, unsigned(ss::kMaxItems));
        const float quota_x =
            a.x + (kPad + std::ceil(k::TextWidth("Scene Outliner", k::Role::Title)) + 9.0f) * s;
        const bool full = scene_count >= unsigned(ss::kMaxItems);
        badge(dl, quota, ImVec2(quota_x, a.y + 11.0f * s), s,
              full ? tint(t::camera_marker_selected, .2f) : tint(t::accent_default, .28f),
              t::U32(full ? t::camera_marker_selected
                          : t::Mix(t::accent_hover, t::text_primary, .55f)));
        if (icon_button("##studio-out-close", Ico::Close, ImVec2(b.x - pad - 26.0f * s, a.y + 7.0f * s),
                        s, with_key("Hide the Scene Outliner", SceneKey::Outliner).c_str()))
            studio_outliner_open_ = false;
        hairline(dl, a.x + s, b.x - s, a.y + kHeader * s, s);

        // Filter.
        float y = a.y + (kHeader + 10.0f) * s;
        search_field("##studio-out-filter", studio_outliner_filter_,
                     int(sizeof(studio_outliner_filter_)),
                     ImRect(ImVec2(a.x + pad, y), ImVec2(b.x - pad, y + 30.0f * s)), s,
                     "Filter, or drag a row onto its parent");
        y += 38.0f * s;

        // Shift multi-select summary.
        if (multi_count > 1u) {
            char summary[48];
            std::snprintf(summary, sizeof(summary), "%u selected", multi_count);
            badge(dl, summary, ImVec2(a.x + pad, y + 1.0f * s), s, t::U32(t::bg_rail_selected),
                  t::U32(t::text_primary), 20.0f);
            const float clear_w = std::ceil(k::TextWidth("Clear selection", k::Role::Small)) * s;
            const ImVec2 clear_at(b.x - pad - clear_w, y + 1.0f * s);
            const Press clear = press("##studio-out-ms-clear", clear_at, ImVec2(clear_w, 20.0f * s));
            k::PaintText(dl, k::Role::Small, "Clear selection", ImVec2(clear_at.x, y + 3.0f * s),
                         16, t::U32(clear.hovered ? t::text_primary : t::text_muted));
            if (clear.clicked)
                sandbox.multi_select_mask =
                    sandbox.selected < 64u ? (1ull << sandbox.selected) : 0ull;
            y += out_multi * s;
        }

        // Hierarchy rows.
        const float foot_top = b.y - (out_foot + out_zone) * s;
        const float list_h = std::max(kRowH * s, foot_top - y);
        const bool list_scrolls = list_wanted > list_h + .5f;
        ImGui::SetCursorScreenPos(ImVec2(a.x + 8.0f * s, y));
        ImGui::BeginChild("##studio-out-list", ImVec2(b.x - a.x - 16.0f * s, list_h),
                          ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground |
                              (list_scrolls ? 0 : ImGuiWindowFlags_NoScrollbar));
        if (rows.empty()) {
            auto* rdl = ImGui::GetWindowDrawList();
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const bool filtered = studio_outliner_filter_[0] != 0 && scene_count > 0;
            k::PaintText(rdl, k::Role::Body,
                         filtered ? "No object matches this filter." : "Nothing placed yet.",
                         ImVec2(at.x + 6.0f * s, at.y + 4.0f * s), 18, t::U32(t::text_muted));
            k::PaintText(rdl, k::Role::Small,
                         filtered ? "Clear the filter to see every object."
                                  : "Open the Library above and drag something in.",
                         ImVec2(at.x + 6.0f * s, at.y + 23.0f * s), 16, t::U32(t::text_dim));
        }
        const float row_w = ImGui::GetContentRegionAvail().x - (list_scrolls ? 4.0f * s : 0.0f);
        const ImVec2 list_origin = ImGui::GetCursorScreenPos();
        const auto collab_rows = editor_collab_snapshot();
        // Stage Collab: a Viewer selects, focuses and deselects, but never
        // reparents, hides, renames, duplicates, unparents, deletes or clears.
        const bool out_view_only = collab_rows && collab_rows->view_only();
        for (std::size_t at = 0; at < rows.size(); ++at) {
            const unsigned idx = rows[at].index;
            const unsigned depth = rows[at].depth;
            const bool is_attached = rows[at].attached;
            const ss::Item& item = scene_ptr->items[idx];
            const char* name = item_display_name(item);
            ImGui::PushID(int(idx));
            auto* rdl = ImGui::GetWindowDrawList();
            const ImVec2 p0(list_origin.x, list_origin.y + float(at) * (kRowH + kRowGap) * s);
            const ImVec2 p1(p0.x + row_w, p0.y + kRowH * s);
            const bool primary = idx == sandbox.selected;
            const bool selected =
                primary || (idx < 64u && (sandbox.multi_select_mask & (1ull << idx)) != 0);
            const float eye_w = 28.0f * s;
            const Press row = press("##row", p0, ImVec2(row_w - eye_w, kRowH * s));
            if (row.clicked) {
                const std::uint64_t bit = idx < 64u ? (1ull << idx) : 0ull;
                if (io.KeyShift && bit) {
                    if (sandbox.selected < scene_count && sandbox.selected < 64u)
                        sandbox.multi_select_mask |= (1ull << sandbox.selected);
                    if ((sandbox.multi_select_mask & bit) && sandbox.multi_select_mask != bit)
                        sandbox.multi_select_mask &= ~bit;
                    else
                        sandbox.multi_select_mask |= bit;
                } else {
                    sandbox.multi_select_mask = bit;
                }
                sandbox.selected = idx;
                sandbox.select_pending = true;
                sandbox.select_pending_seq = 0;
                sandbox.select_pending_until = ImGui::GetTime() + 1.0;
                sandbox.mirror_uid = item.uid;
                d.send(EditorAction::SceneSandboxSelect, idx);
            }
            if (row.hovered && ImGui::IsMouseClicked(1)) {
                sandbox.selected = idx;
                sandbox.multi_select_mask = idx < 64u ? (1ull << idx) : 0ull;
                sandbox.select_pending = true;
                sandbox.select_pending_seq = 0;
                sandbox.select_pending_until = ImGui::GetTime() + 1.0;
                sandbox.mirror_uid = item.uid;
                d.send(EditorAction::SceneSandboxSelect, idx);
                studio_menu_uid_ = item.uid;
                studio_menu_request_ = true;
            }
            bool drop_target = false;
            if (!out_view_only &&
                ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoDisableHover |
                                           ImGuiDragDropFlags_SourceNoPreviewTooltip)) {
                studio_drag_row_ = int(idx);
                ImGui::SetDragDropPayload("DOLLY_OUTLINER_ROW", &idx, sizeof(idx));
                ImGui::EndDragDropSource();
                char tip[96];
                std::snprintf(tip, sizeof(tip), "Drop %s on its new parent", name);
                k::ShowTooltip(tip);
            }
            if (!out_view_only && ImGui::BeginDragDropTarget()) {
                drop_target = true;
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(
                        "DOLLY_OUTLINER_ROW", ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
                    const unsigned child_idx = *static_cast<const unsigned*>(payload->Data);
                    send_studio_attach(d, *scene_ptr, scene_count, poses_ptr.get(), child_idx,
                                       idx);
                    studio_drag_row_ = -1;
                }
                ImGui::EndDragDropTarget();
            }
            // Kara's neutral #1F2027 selected row fill (never blue).
            if (selected) {
                rdl->AddRectFilled(p0, p1, t::U32(t::list_selected), 4.0f * s);
                if (primary)
                    rdl->AddRect(ImVec2(p0.x + .5f * s, p0.y + .5f * s),
                                 ImVec2(p1.x - .5f * s, p1.y - .5f * s),
                                 t::U32(t::border_chip), 3.5f * s, 0, s);
            } else if (row.hovered) {
                rdl->AddRectFilled(p0, p1, t::U32(t::list_hover), 4.0f * s);
            }
            if (drop_target)
                rdl->AddRect(ImVec2(p0.x + .5f * s, p0.y + .5f * s),
                             ImVec2(p1.x - .5f * s, p1.y - .5f * s), t::U32(t::text_primary),
                             3.5f * s, 0, 1.5f * s);
            const float cy = (p0.y + p1.y) * .5f;
            float x = p0.x + 8.0f * s;
            if (depth > 0u) {
                // The connector elbow from the parent row above (supports multi-level depth).
                const unsigned indent_levels = std::min(depth, 4u);
                const ImU32 elbow = t::U32(t::text_dim);
                const float ex = x + (float(indent_levels - 1u) * 16.0f + 7.0f) * s;
                rdl->AddLine(ImVec2(ex, p0.y - kRowGap * s), ImVec2(ex, cy), elbow, s);
                rdl->AddLine(ImVec2(ex, cy), ImVec2(ex + 8.0f * s, cy), elbow, s);
                x += (float(indent_levels - 1u) * 16.0f + 20.0f) * s;
            }
            const ImVec4 ink = !item.visible()        ? t::text_dim
                               : selected || row.hovered ? t::text_primary
                                                         : t::text_muted;
            if (ID3D11ShaderResourceView* thumb = find_item_thumbnail(d, sandbox, item)) {
                const ImVec2 t0(x, cy - 10.0f * s);
                const ImVec2 t1(x + 20.0f * s, cy + 10.0f * s);
                rdl->AddRectFilled(t0, t1, t::U32(t::bg_surface), 4.0f * s);
                rdl->AddImageRounded(reinterpret_cast<ImTextureID>(thumb), t0, t1, ImVec2(0, 0),
                                     ImVec2(1, 1),
                                     ImGui::GetColorU32(ImVec4(1, 1, 1, item.visible() ? 1.0f : 0.45f)),
                                     4.0f * s);
                rdl->AddRect(t0, t1, t::U32(primary ? t::border_chip : t::border_default),
                             4.0f * s, 0, s);
            } else {
                icon(rdl, item_icon(item), ImVec2(x + 10.0f * s, cy), s,
                     t::U32(primary && item.visible() ? t::text_primary : ink));
            }
            x += 26.0f * s;
            // Right side: the eye, then the bone chip (held props) or the kind.
            const float eye_x = p1.x - eye_w + 1.0f * s;
            float right = eye_x - 4.0f * s;
            const rig::Pose* pose = poses_ptr ? poses_ptr->find(item.uid) : nullptr;
            // Soft lock: a remote peer dragging this object owns it for now.
            if (const CollabPeer* editing =
                    collab_rows && collab_show_locks_ ? collab_rows->editing(item.uid)
                                                      : nullptr) {
                char text[48];
                std::snprintf(text, sizeof(text), "Editing: %s", editing->name);
                const float room = std::max(60.0f, (right - x) / s - 70.0f);
                const std::string chip = fit_text(text, room - 26.0f, k::Role::Chip);
                right -= peer_chip_width(chip.c_str()) * s;
                peer_chip(rdl, chip.c_str(), editing->color_rgba, ImVec2(right, cy - 9.0f * s), s);
                right -= 6.0f * s;
                ++collab_frame_drawn().outliner_badges;
            } else if (is_attached && pose && pose->attach.active()) {
                static constexpr const char* kPoints[rig::kAttachPointCount]{
                    "Hand R", "Hand L", "Head", "Pelvis", "Chest"};
                const char* point =
                    pose->attach.on_bone()
                        ? "Bone"
                        : kPoints[std::min<std::size_t>(std::size_t(pose->attach.point),
                                                        rig::kAttachPointCount - 1)];
                right -= badge_width(point) * s;
                badge(rdl, point, ImVec2(right, cy - 9.0f * s), s, tint(t::accent_default, .26f),
                      t::U32(t::Mix(t::accent_hover, t::text_primary, .55f)));
                right -= 6.0f * s;
            } else {
                const char* kind = item_kind_label(item);
                const float kind_w = std::ceil(k::TextWidth(kind, k::Role::Small)) * s;
                right -= kind_w;
                k::PaintText(rdl, k::Role::Small, kind, ImVec2(right, cy - 8.0f * s), 16,
                             t::U32(t::text_dim));
                right -= 8.0f * s;
            }
            k::PaintText(rdl, k::Role::BodyMedium,
                         fit_text(name, std::max(20.0f, (right - x) / s), k::Role::BodyMedium)
                             .c_str(),
                         ImVec2(x, cy - 9.0f * s), 18, t::U32(ink));
            const double eye_now = ImGui::GetTime();
            const bool eff_visible =
                (sandbox.effective_flags(item, eye_now) & ss::kRowVisible) != 0;
            ImGui::BeginDisabled(out_view_only);
            const bool eye_clicked =
                icon_button("##eye", eff_visible ? Ico::Eye : Ico::EyeOff,
                            ImVec2(eye_x, cy - 12.0f * s), s,
                            eff_visible ? "Hide this object." : "Show this object.", 24.0f,
                            false, 15.0f);
            ImGui::EndDisabled();
            if (eye_clicked && !out_view_only) {
                const double word = flag_word_for_visibility(item, !eff_visible);
                CameraPose p{};
                p[0] = word;
                if (d.send(EditorAction::SceneSandboxSetFlags, idx, &p))
                    sandbox.set_pending_flags(item.uid, std::uint32_t(word), eye_now);
            }
            ImGui::PopID();
        }
        if (!rows.empty()) {
            ImGui::SetCursorScreenPos(list_origin);
            ImGui::Dummy(ImVec2(1.0f, list_wanted));
        }
        // Outliner row right-click menu: Rename, Duplicate, Focus, Unparent, Delete.
        if (studio_menu_request_) {
            studio_menu_request_ = false;
            ImGui::OpenPopup("##studio-out-menu");
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * s, 8 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10 * s, 6 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6 * s);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, std::max(1.0f, s));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, t::Rgb(0x131418));
        ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
        ImGui::PushStyleColor(ImGuiCol_Text, t::text_primary);
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, t::text_muted);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Separator, t::border_soft);
        if (ImGui::BeginPopup("##studio-out-menu")) {
            ImGui::SetWindowFontScale(font_scale);
            auto out_menu_item = [&](const char* item_label, bool enabled = true) {
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                const float row_h = ImGui::GetTextLineHeight();
                const float row_w = std::max(ImGui::GetContentRegionAvail().x, 40.0f * s);
                const bool hov = enabled && ImGui::IsWindowHovered() &&
                                 ImGui::IsMouseHoveringRect(
                                     ImVec2(p0.x - 4.0f * s, p0.y - 2.0f * s),
                                     ImVec2(p0.x + row_w + 4.0f * s, p0.y + row_h + 2.0f * s));
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      !enabled ? t::text_dim : hov ? t::text_primary : t::text_muted);
                const bool clicked = ImGui::MenuItem(item_label, nullptr, false, enabled);
                ImGui::PopStyleColor();
                if (hov)
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                return clicked;
            };
            int found_idx = -1;
            if (scene_ptr) {
                for (unsigned i = 0; i < scene_count; ++i)
                    if (scene_ptr->items[i].uid == studio_menu_uid_)
                        found_idx = int(i);
            }
            if (found_idx < 0) {
                ImGui::CloseCurrentPopup();
            } else {
                const ss::Item& item = scene_ptr->items[found_idx];
                const char* label = item_display_name(item);
                const rig::Pose* pose = poses_ptr ? poses_ptr->find(item.uid) : nullptr;
                const bool attached = pose && pose->attach.active();
                ImGui::PushFont(k::fonts::Get(k::Role::BodyMedium));
                ImGui::TextColored(t::text_primary, "%s", label);
                ImGui::PopFont();
                ImGui::Separator();
                if (out_menu_item("Rename...", !out_view_only)) {
                    studio_rename_uid_ = item.uid;
                    std::snprintf(studio_rename_, sizeof(studio_rename_), "%s", label);
                    studio_rename_request_ = true;
                    studio_rename_focus_ = true;
                }
                if (out_menu_item("Duplicate", !out_view_only && scene_count < ss::kMaxItems))
                    d.send(EditorAction::SceneSandboxDuplicate, double(found_idx));
                if (out_menu_item("Focus"))
                    d.send(EditorAction::SceneSandboxFocusCamera, double(found_idx));
                if (attached && out_menu_item("Unparent", !out_view_only))
                    send_studio_detach(d, *scene_ptr, scene_count, poses_ptr.get(),
                                       unsigned(found_idx));
                ImGui::Separator();
                if (out_menu_item("Delete", !out_view_only))
                    d.send(EditorAction::SceneSandboxDelete, double(found_idx));
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(7);
        ImGui::PopStyleVar(4);
        if (studio_rename_request_) {
            studio_rename_request_ = false;
            ImGui::OpenPopup("##studio-obj-rename");
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * s, 10 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6 * s, 8 * s));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6 * s);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4 * s);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1 * s);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, t::Rgb(0x131418));
        ImGui::PushStyleColor(ImGuiCol_Border, t::border_default);
        ImGui::PushStyleColor(ImGuiCol_Text, t::text_primary);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, t::bg_field);
        if (ImGui::BeginPopup("##studio-obj-rename")) {
            ImGui::SetWindowFontScale(font_scale);
            int found_idx = -1;
            if (scene_ptr) {
                for (unsigned i = 0; i < scene_count; ++i)
                    if (scene_ptr->items[i].uid == studio_rename_uid_)
                        found_idx = int(i);
            }
            if (found_idx < 0) {
                ImGui::CloseCurrentPopup();
            } else {
                k::PaintText(ImGui::GetWindowDrawList(), k::Role::Small, "Rename object",
                             ImGui::GetCursorScreenPos(), 14, t::U32(t::text_muted));
                ImGui::Dummy(ImVec2(1, 14 * s));
                if (studio_rename_focus_) {
                    ImGui::SetKeyboardFocusHere();
                    studio_rename_focus_ = false;
                }
                ImGui::SetNextItemWidth(200 * s);
                const bool entered = ImGui::InputText(
                    "##studio-obj-rename-text", studio_rename_, camera_cuts::kNameMaxBytes + 1,
                    ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
                double words[camera_cuts::kNameWords]{};
                std::size_t length = std::strlen(studio_rename_);
                const char* text = studio_rename_;
                while (length && *text == ' ') {
                    ++text;
                    --length;
                }
                while (length && text[length - 1] == ' ')
                    --length;
                char trimmed[camera_cuts::kNameBytes]{};
                std::memcpy(trimmed, text, std::min(length, camera_cuts::kNameMaxBytes));
                const bool valid = camera_cuts::encode_name(trimmed, words);
                ImGui::BeginDisabled(!valid || out_view_only);
                const bool save =
                    ImGui::Button("Save##studio-obj-rename-save", ImVec2(96 * s, 26 * s));
                ImGui::EndDisabled();
                ImGui::SameLine();
                const bool cancel =
                    ImGui::Button("Cancel##studio-obj-rename-cancel", ImVec2(96 * s, 26 * s)) ||
                    ImGui::IsKeyPressed(ImGuiKey_Escape);
                if ((save || entered) && valid && !out_view_only) {
                    CameraPose p{};
                    for (std::size_t w = 0; w < camera_cuts::kNameWords; ++w)
                        p[w] = words[w];
                    d.send(EditorAction::SceneSandboxRename, double(found_idx), &p);
                    ImGui::CloseCurrentPopup();
                } else if (cancel) {
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(5);
        ImGui::EndChild();

        // Footer: while dragging a row, swaps in-place to the unparent drop target
        // (zero card height bounce); otherwise shows shadow budget, Save, Clear.
        const float foot_y = b.y - out_foot * s;
        hairline(dl, a.x + s, b.x - s, foot_y + 8.0f * s, s);
        const float buttons_y = (b.y - a.y) / s - 12.0f - 30.0f;
        if (dragging_row) {
            const ImVec2 z0(a.x + pad, a.y + buttons_y * s);
            const ImVec2 z1(b.x - pad, a.y + (buttons_y + 30.0f) * s);
            ImGui::SetCursorScreenPos(z0);
            ImGui::InvisibleButton("##studio-unparent-drop", ImVec2(z1.x - z0.x, z1.y - z0.y));
            bool over = false;
            if (!out_view_only && ImGui::BeginDragDropTarget()) {
                over = true;
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(
                        "DOLLY_OUTLINER_ROW", ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
                    const unsigned child_idx = *static_cast<const unsigned*>(payload->Data);
                    send_studio_detach(d, *scene_ptr, scene_count, poses_ptr.get(), child_idx);
                    studio_drag_row_ = -1;
                }
                ImGui::EndDragDropTarget();
            }
            if (over)
                dl->AddRectFilled(z0, z1, tint(t::accent_default, .22f), 4.0f * s);
            dashed_rect(dl, z0, z1, t::U32(over ? t::accent_hover : t::border_default), s);
            const char* zone = "Drop here to unparent";
            const float zone_w = k::TextWidth(zone, k::Role::Small) * s;
            k::PaintText(dl, k::Role::Small, zone,
                         ImVec2((z0.x + z1.x - zone_w) * .5f, z0.y + 7.0f * s), 16,
                         t::U32(over ? t::text_primary : t::text_muted));
        } else {
            const ss::ShadowBudget budget =
                scene_count ? ss::scene_shadow_budget(scene_ptr->items.data(), scene_count)
                            : ss::ShadowBudget{};
            char shadows[40];
            std::snprintf(shadows, sizeof(shadows), "%u/32 shadows", budget.total);
            k::PaintText(dl, k::Role::Small, shadows,
                         ImVec2(a.x + kPad * s, a.y + (buttons_y + 7.0f) * s), 16,
                         t::U32(budget.total > 32u ? t::camera_marker_selected : t::text_muted));
            if (ImGui::IsMouseHoveringRect(
                    ImVec2(a.x + pad, a.y + buttons_y * s),
                    ImVec2(a.x + pad + 110.0f * s, a.y + (buttons_y + 30.0f) * s)) &&
                ImGui::IsWindowHovered())
                k::ShowTooltip(
                    "Shadow maps the scene's lights use, out of the 32 the engine draws.");
            const bool confirming =
                sandbox.clear_confirm && ImGui::GetTime() <= sandbox.clear_confirm_until;
            if (sandbox.clear_confirm && !confirming)
                sandbox.clear_confirm = false;
            const char* clear_label =
                confirming ? "Confirm clear###studio-out-clear" : "Clear###studio-out-clear";
            const float clear_w = confirming ? 104.0f : 58.0f;
            const float design_w = (b.x - a.x) / s;
            k::BeginRegion(a, design_w);
            k::At(design_w - 12.0f - clear_w - 6.0f - 58.0f, buttons_y);
            if (k::Button("Save###studio-out-save", 58, k::Btn::Secondary,
                          !state.ready || state.busy || state.playing))
                d.send(EditorAction::SaveShot, 0);
            k::ItemTooltip("Save the shot with its scene, rig poses and Anim timeline (Ctrl+S).");
            k::At(design_w - 12.0f - clear_w, buttons_y);
            if (k::Button(clear_label, clear_w, confirming ? k::Btn::Primary : k::Btn::Secondary,
                          !scene_count || out_view_only)) {
                if (confirming) {
                    if (d.send(EditorAction::SceneSandboxClearAll, 0))
                        clear_sandbox_override();
                    sandbox.clear_confirm = false;
                } else {
                    sandbox.clear_confirm = true;
                    sandbox.clear_confirm_until = ImGui::GetTime() + 3.0;
                }
            }
            k::ItemTooltip(confirming ? "Click again to remove every placed object."
                                      : "Remove every placed object (asks once more).");
            k::EndRegion();
        }
        ImGui::End();
    } else {
        studio_card_h_[1] = 0.0f;
    }
    {
        // One guard for the whole left column: the viewport refuses it.
        const ImVec4& lib = studio_rects_[0];
        const ImVec4& out = studio_rects_[1];
        if (lib.z > lib.x || out.z > out.x) {
            const float bottom = out.z > out.x ? out.w : lib.w;
            rail_drawer_rects_[6] = ImVec4(left_x, column_top, left_x + left_w, bottom);
        }
    }

    // ---- 2. right edge: empty until an object is selected --------------------------------------
    bool studio_clips_embedded_drawn = false;
    if (cards && sandbox.selected < scene_count) {
        const ss::Item& item = scene_ptr->items[sandbox.selected];
        const bool hero = item.rig();
        if (!hero)
            studio_right_tab_ = 0;
        // Clicking + Add Clip from the Anim dock opens clip_popup for the selected
        // hero: switch straight to the Rig tab so the embedded Clip Browser appears.
        if (hero && sandbox.clip_popup.open && sandbox.clip_popup.uid == item.uid)
            studio_right_tab_ = 1;
        const bool rig_tab = hero && studio_right_tab_ == 1;
        const bool clips_embedded =
            rig_tab && sandbox.clip_popup.open && sandbox.clip_popup.uid == item.uid;
        constexpr float kHead = 48.0f;
        const float tabs_h = hero ? 40.0f : 0.0f;
        const float multi_h = multi_count > 1u ? 40.0f : 0.0f;
        const float body_top = kHead + 12.0f + tabs_h + multi_h;
        const float wanted =
            clips_embedded ? avail : (body_top + studio_insp_body_ + kPad) * s;
        const bool scroll = !clips_embedded && wanted > avail + .5f;
        const float card_h = std::round(studio_card_height(2, std::min(wanted, avail)));
        const float card_w = std::round((kBody + 2.0f * kPad) * s + (scroll ? lane : 0.0f));
        ImGui::SetNextWindowPos(ImVec2(std::round(dw - card_w - margin), std::round(column_top)));
        ImGui::SetNextWindowSize(ImVec2(card_w, card_h));
        ImGui::Begin("##studio-inspector", nullptr, flags);
        ImGui::SetWindowFontScale(font_scale);
        auto* dl = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetWindowPos();
        const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
        glass(dl, rail_background_, a, b, s, kRadius);
        hovered_studio |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        studio_rects_[2] = ImVec4(a.x, a.y, b.x, b.y);
        rail_drawer_rects_[7] = studio_rects_[2];

        // One clean header: mini thumbnail (or kind glyph), name, kind badge, deselect.
        const float head_cy = a.y + kHead * .5f * s;
        const ImVec2 glyph_a(a.x + 12.0f * s, head_cy - 14.0f * s);
        const ImVec2 glyph_b(glyph_a.x + 28.0f * s, glyph_a.y + 28.0f * s);
        if (ID3D11ShaderResourceView* thumb = find_item_thumbnail(d, sandbox, item)) {
            dl->AddRectFilled(glyph_a, glyph_b, t::U32(t::bg_surface), 6.0f * s);
            dl->AddImageRounded(reinterpret_cast<ImTextureID>(thumb), glyph_a, glyph_b,
                                ImVec2(0, 0), ImVec2(1, 1),
                                ImGui::GetColorU32(ImVec4(1, 1, 1, 1)), 6.0f * s);
            dl->AddRect(glyph_a, glyph_b, t::U32(t::border_default), 6.0f * s, 0, s);
        } else {
            dl->AddRectFilled(glyph_a, glyph_b, t::U32(t::bg_field), 6.0f * s);
            icon(dl, item_icon(item), ImVec2(glyph_a.x + 14.0f * s, head_cy), s,
                 t::U32(t::text_muted));
        }
        const float close_x = b.x - 12.0f * s - 26.0f * s;
        if (icon_button("##studio-insp-close", Ico::Close, ImVec2(close_x, head_cy - 13.0f * s), s,
                        "Deselect and clear the right edge.")) {
            // Guard the deselect until the editor publishes it, or the next
            // DLYSCN01 sync snaps the inspector straight back open.
            sandbox.selected = ~0u;
            sandbox.multi_select_mask = 0;
            sandbox.select_pending = true;
            sandbox.select_pending_seq = scene_ptr ? scene_ptr->sequence : 0;
            sandbox.select_pending_until = ImGui::GetTime() + 1.0;
            d.send(EditorAction::SceneSandboxSelect, -1);
        }
        const char* kind = item_kind_label(item);
        const float name_x = glyph_a.x + 38.0f * s;
        const float kind_w = badge_width(kind) * s;
        // Stage Collab: a Viewer sees "View only"; a remote drag shows its owner.
        const auto collab_insp = editor_collab_snapshot();
        const CollabPeer* insp_editing = collab_insp ? collab_insp->editing(item.uid) : nullptr;
        std::string collab_chip;
        if (insp_editing)
            collab_chip = std::string("Edited by ") + insp_editing->name;
        else if (collab_insp && collab_insp->view_only())
            collab_chip = "View only";
        float chip_x = close_x - 6.0f * s;
        if (!collab_chip.empty()) {
            collab_chip = fit_text(collab_chip.c_str(), 130.0f, k::Role::Chip);
            const float cw = (insp_editing ? peer_chip_width(collab_chip.c_str())
                                           : badge_width(collab_chip.c_str())) *
                             s;
            chip_x -= cw;
            if (insp_editing)
                peer_chip(dl, collab_chip.c_str(), insp_editing->color_rgba,
                          ImVec2(chip_x, head_cy - 9.0f * s), s);
            else
                badge(dl, collab_chip.c_str(), ImVec2(chip_x, head_cy - 9.0f * s), s,
                      tint(kCollabAmber, .26f), t::U32(t::text_primary));
            collab_frame_drawn().view_only_badge = !insp_editing;
        }
        // A Viewer inspects every page read-only: the transform tools, Delete,
        // Duplicate, Aim, Swap, attachment, rig / pose, light and FX controls
        // all grey out (and their sends refuse), while Focus stays live
        // (dolly_rail_drawers.cpp) and the header's Deselect sits outside.
        const bool insp_view_only = collab_insp && collab_insp->view_only();
        const float name_room = (chip_x - 6.0f * s - name_x - 8.0f * s - kind_w) / s;
        const std::string name =
            fit_text(item_display_name(item), std::max(24.0f, name_room), k::Role::Title);
        k::PaintText(dl, k::Role::Title, name.c_str(), ImVec2(name_x, head_cy - 9.0f * s), 18,
                     t::U32(t::text_primary));
        const float kind_x =
            name_x + (std::ceil(k::TextWidth(name.c_str(), k::Role::Title)) + 8.0f) * s;
        badge(dl, kind, ImVec2(kind_x, head_cy - 9.0f * s), s, t::U32(t::button_default),
              t::U32(t::text_muted));
        hairline(dl, a.x + s, b.x - s, a.y + kHead * s, s);

        float cursor = kHead + 12.0f;
        if (hero) {
            k::BeginRegion(ImVec2(a.x + kPad * s, a.y + cursor * s), kBody);
            k::BeginRow(30, 4);
            const float tab_w = (kBody - 4.0f) * .5f;
            if (k::Tab("Object###studio-right-object", studio_right_tab_ == 0, tab_w)) {
                studio_right_tab_ = 0;
                if (sandbox.clip_popup.open)
                    clip_popup_close(d);
            }
            if (k::Tab("Rig###studio-right-rig", studio_right_tab_ == 1, tab_w))
                studio_right_tab_ = 1;
            k::EndRow();
            k::EndRegion();
            cursor += tabs_h;
        }
        if (multi_count > 1u) {
            char group[40];
            std::snprintf(group, sizeof(group), "%u objects", multi_count);
            k::BeginRegion(ImVec2(a.x + kPad * s, a.y + cursor * s), kBody);
            k::BeginRow(30, 6);
            k::Text(group, t::text_muted, k::Role::BodyMedium, 18);
            const char* pivot = sandbox.group_pivot_mode == 0 ? "Pivot: centroid###studio-pivot"
                                                              : "Pivot: active###studio-pivot";
            const float pivot_w = std::ceil(k::TextWidth(pivot) + 26.0f);
            k::Spring(pivot_w);
            if (k::Button(pivot, pivot_w))
                sandbox.group_pivot_mode = 1 - sandbox.group_pivot_mode;
            k::ItemTooltip("What a group transform turns around: the selection's centre or the "
                           "active object.");
            k::EndRow();
            k::EndRegion();
            cursor += multi_h;
        }

        const float view_h = card_h - (cursor + kPad) * s;
        const int previous_page = sandbox.page;
        studio_hide_scene_tabs_ = studio_hide_titles_ = studio_hide_footer_ = true;
        if (clips_embedded) {
            studio_clips_embedded_drawn = true;
            draw_studio_clip_browser(state, ImVec2(a.x + kPad * s, a.y + cursor * s), kBody,
                                     std::max(120.0f, view_h / s));
        } else if (rig_tab) {
            // Keep the Rig header (Idle / Bind / Reset + Pose / Clips / Cloth)
            // pinned above the scroll child so long Pose/Clips/Hands bodies
            // never scroll the header off-screen.
            const ImVec2 rig_head_pos(a.x + kPad * s, a.y + cursor * s);
            k::BeginRegion(rig_head_pos, kBody);
            {
                f::Greyed viewer(insp_view_only);
                draw_rig_drawer(state, false, true);
            }
            const float head = k::EndRegion();
            const float body_offset = head + 12.0f;
            if (scroll)
                hairline(dl, a.x + kPad * s, b.x - kPad * s,
                         a.y + (cursor + head + 6.0f) * s, s);
            const float rig_view_h = std::max(40.0f * s, view_h - body_offset * s);
            const float page_h = studio_embed_body(
                "##studio-insp-scroll",
                ImVec2(a.x + kPad * s, a.y + (cursor + body_offset) * s), kBody, rig_view_h,
                scroll, [&](ImVec2 origin) {
                    k::BeginRegion(origin, kBody);
                    f::Greyed viewer(insp_view_only);
                    draw_kara_drawer(state, 7, false);
                });
            studio_insp_body_ = body_offset + page_h;
        } else {
            sandbox.page = 2;
            studio_inspector_only_ = true;
            studio_insp_body_ = studio_embed_body(
                "##studio-insp-scroll", ImVec2(a.x + kPad * s, a.y + cursor * s), kBody, view_h,
                scroll, [&](ImVec2 origin) {
                    k::BeginRegion(origin, kBody);
                    f::Greyed viewer(insp_view_only);
                    draw_kara_drawer(state, 6, false);
                });
            studio_inspector_only_ = false;
            sandbox.page = previous_page;
        }
        studio_hide_scene_tabs_ = studio_hide_titles_ = studio_hide_footer_ = false;
        ImGui::End();
    } else {
        studio_card_h_[2] = 0.0f;
        studio_insp_body_ = 300.0f;
    }
    // If Browse clips was open in Studio and the user deselected, closed the
    // inspector, or switched objects while cards are visible, release it now.
    // Guard against closing on the exact frame it opened or while Curves is fullscreen.
    if (sandbox.clip_popup.open && cards && !studio_clips_embedded_drawn &&
        sandbox.clip_popup.frame != ImGui::GetFrameCount())
        clip_popup_close(d);

    // ---- 3. tool strip, docked on the dock's top edge ------------------------------------------
    // The strip is the dock's own tab: same glass, flat bottom on the dock's
    // top edge, following the dock when it is dragged.
    float drawer_floor = dh - 58.0f * s; // top of the Whisper Bar minus its gap
    if (strip_on) {
        char outliner_key[32]{}, search_key[32]{}, layout_key[32]{}, count[16]{};
        scene_key_text(SceneKey::Outliner, outliner_key, sizeof(outliner_key));
        scene_key_text(SceneKey::Search, search_key, sizeof(search_key));
        scene_key_text(SceneKey::StudioLayout, layout_key, sizeof(layout_key));
        std::snprintf(count, sizeof(count), "%u", scene_count);
        Pill outliner_pill;
        outliner_pill.glyph = Ico::Outliner;
        outliner_pill.label = "Outliner";
        outliner_pill.count = count;
        outliner_pill.key = outliner_key;
        outliner_pill.on = studio_outliner_open_;
        Pill search_pill;
        search_pill.glyph = Ico::Search;
        search_pill.label = "Search";
        search_pill.key = search_key;
        search_pill.on = studio_palette_open_;
        // Stage Collab: a live dot and the room's head count while connected.
        const auto collab_strip = editor_collab_snapshot();
        const bool collab_live = collab_strip && collab_strip->state != kCollabDisconnected;
        char collab_count[16]{};
        if (collab_strip && collab_strip->connected())
            std::snprintf(collab_count, sizeof(collab_count), "%u",
                          unsigned(collab_strip->peer_count));
        Pill collab_pill;
        collab_pill.glyph = Ico::People;
        collab_pill.label = "Collab";
        collab_pill.count = collab_count;
        collab_pill.on = studio_collab_open_;
        // Camera-preview PiP: an icon-only toggle beside Search.
        Pill pip_pill;
        pip_pill.glyph = Ico::Monitor;
        pip_pill.on = pip_.open;
        Pill classic_pill;
        classic_pill.glyph = Ico::Classic;
        classic_pill.label = "Classic";
        classic_pill.key = layout_key;
        const auto rec_strip = editor_recording_status();
        const bool rec_active = editor_recording_locks_cameras(rec_strip.state);
        const bool rec_finishing = rec_strip.state == video::State::finalizing;
        Pill rec_pill;
        rec_pill.glyph = Ico::Export;
        rec_pill.label = rec_finishing ? "Finalizing..." : "Finish recording";
        rec_pill.on = true;
        constexpr float kEdge = 6.0f, kGap = 2.0f, kSep = 13.0f;
        float width = kEdge;
        for (const Tool& tool : kTools) {
            if (tool.replay_only && !is_replay)
                continue;
            Pill p;
            p.glyph = tool.glyph;
            p.label = tool.label;
            width += pill_width(p) + kGap;
        }
        constexpr float kCollapseW = 26.0f;
        if (rec_active)
            width += kSep - kGap + pill_width(rec_pill) + kGap;
        width += kSep - kGap + pill_width(outliner_pill) + kGap + pill_width(search_pill) + kGap +
                 pill_width(pip_pill);
        if (!is_replay)
            width += kGap + pill_width(collab_pill);
        if (is_replay)
            width += kSep + pill_width(classic_pill);
        width += kSep + kCollapseW + kEdge;
        const float strip_w = std::round(std::min(width * s, dock_w - 24.0f * s));
        const float strip_x = std::round(dock_x + (dock_w - strip_w) * .5f);
        const float strip_y = dock_y - strip_h;
        ImGui::SetNextWindowPos(ImVec2(strip_x, strip_y));
        ImGui::SetNextWindowSize(ImVec2(strip_w, strip_h));
        ImGui::Begin("##studio-toolbar", nullptr, flags);
        ImGui::SetWindowFontScale(font_scale);
        auto* dl = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetWindowPos();
        const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
        // The window clips the glass two pixels past its bottom, so the tab
        // has no edge of its own there: the dock's top edge is the seam.
        glass(dl, rail_background_, a, ImVec2(b.x, b.y + 2.0f * s), s, kRadius,
              ImDrawFlags_RoundCornersTop);
        hovered_studio |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        studio_rects_[3] = ImVec4(a.x, a.y, b.x, b.y);
        rail_drawer_rects_[0] = studio_rects_[3];

        const float pill_y = a.y + 5.0f * s;
        float x = a.x + kEdge * s;
        auto separator = [&] {
            const float sx = std::round(x + (kSep * .5f - kGap) * s);
            dl->AddRectFilled(ImVec2(sx, a.y + 11.0f * s),
                              ImVec2(sx + std::max(1.0f, s), a.y + 25.0f * s),
                              tint(t::border_default, .8f));
            x += (kSep - kGap) * s;
        };
        for (const Tool& tool : kTools) {
            if (tool.replay_only && !is_replay)
                continue;
            Pill p;
            p.glyph = tool.glyph;
            p.label = tool.label;
            p.on = studio_drawer_tab_ == tool.tab;
            ImGui::PushID(tool.tab);
            if (pill("##studio-tool", p, ImVec2(x, pill_y), s, tool.tip))
                studio_drawer_tab_ = p.on ? -1 : tool.tab;
            ImGui::PopID();
            x += (pill_width(p) + kGap) * s;
        }
        if (rec_active) {
            separator();
            if (pill("##studio-tool-finish-rec", rec_pill, ImVec2(x, pill_y), s,
                     rec_finishing ? "Finishing video file..." : "Stop and save the active video recording.") &&
                !rec_finishing)
                d.send(EditorAction::StopVideo);
            x += (pill_width(rec_pill) + kGap) * s;
        }
        separator();
        if (pill("##studio-tool-outliner", outliner_pill, ImVec2(x, pill_y), s,
                 "Show or hide the Scene Outliner."))
            studio_outliner_open_ = !studio_outliner_open_;
        x += (pill_width(outliner_pill) + kGap) * s;
        if (pill("##studio-tool-search", search_pill, ImVec2(x, pill_y), s,
                 "Quick Search: jump to an object, open a drawer or run an action.")) {
            studio_palette_open_ = !studio_palette_open_;
            studio_palette_focus_ = true;
            studio_palette_cursor_ = 0;
            studio_palette_query_[0] = '\0';
        }
        x += (pill_width(search_pill) + kGap) * s;
        if (pill("##studio-tool-pip", pip_pill, ImVec2(x, pill_y), s,
                 "Camera preview: a floating monitor of the Master Shot, any camera or key. "
                 "RMB-drag aims it, the wheel zooms it."))
            toggle_pip();
        x += (pill_width(pip_pill) + kGap) * s;
        if (!is_replay) {
            if (pill("##studio-tool-collab", collab_pill, ImVec2(x, pill_y), s,
                     "Stage Collab: host or join a room, see who is here and who edits what."))
                set_studio_collab_open(!studio_collab_open_);
            if (collab_live) {
                // The room's live dot on the glyph's top-right shoulder.
                const ImVec2 dot(x + 23.0f * s, pill_y + 7.0f * s);
                dl->AddCircleFilled(dot, 4.2f * s, t::U32(t::bg_surface), 14);
                const ImVec4 ink = collab_strip->connected()                    ? kCollabLive
                                   : collab_strip->state == kCollabConnecting ? kCollabAmber
                                                                             : t::status_error;
                dl->AddCircleFilled(dot, 3.0f * s, t::U32(ink), 14);
            }
            collab_frame_drawn().strip_pill = true;
            x += (pill_width(collab_pill) + kGap) * s;
        }
        if (is_replay) {
            separator();
            if (pill("##studio-tool-classic", classic_pill, ImVec2(x, pill_y), s,
                     "Switch back to Kara's Classic top rail."))
                set_studio_layout(false);
            x += (pill_width(classic_pill) + kGap) * s;
        }
        separator();
        const std::string collapse_tip = with_key("Collapse timeline to Whisper Bar", SceneKey::Whisper);
        if (icon_button("##studio-tool-whisper", Ico::ChevronDown, ImVec2(x, pill_y), s,
                        collapse_tip.c_str(), 26.0f, false, 15.0f))
            anim_whisper_ = true;
        ImGui::End();
        drawer_floor = strip_y - 8.0f * s;
    }

    // ---- 4. Kara's drawers, popping upward from the strip ---------------------------------------
    if (studio_drawer_tab_ >= 0 && !curves_full) {
        const unsigned tab = unsigned(studio_drawer_tab_);
        const Tool* tool = tool_for(int(tab));
        // Kara's content columns: 403 for the narrow drawers, 836 for the wide
        // ones; Weather joins Look and Export on the wide two-column deck.
        const bool narrow = tab == 0 || tab == 1 || tab == 5;
        const float pad = narrow ? 21.0f : 31.0f;
        const float content = narrow ? 403.0f : 836.0f;
        constexpr float kHandle = 44.0f, kBodyGap = 16.0f;
        // Handle-bar sub-tabs: each page holds its rows at one fixed drawer
        // height, so switching tabs never moves the handle bar under the cursor.
        struct DeckTabs {
            int count;
            const char* labels[4];
            float body; // fixed body height (design px) across this drawer's pages
        };
        static constexpr DeckTabs kDeckTabs[7]{
            {3, {"Shot##studio-sub", "Guides##studio-sub", "Fly##studio-sub"}, 272.0f},
            {},
            {},
            {4,
             {"Depth of Field##studio-sub", "Scene & FX##studio-sub", "Post-FX##studio-sub",
              "Shaders##studio-sub"},
             294.0f},
            {2, {"Capture##studio-sub", "Camera & Layers##studio-sub"}, 294.0f},
            {},
            {3, {"Conditions##studio-sub", "Sky & Fog##studio-sub", "Ground & Lens##studio-sub"},
             260.0f},
        };
        // A live stage's Export is one calm two-column card with no sub-tabs;
        // the Capture | Camera & Layers deck stays for Replay in Studio layout.
        static constexpr DeckTabs kNoDeck{};
        const DeckTabs& deck = tab == 4 && state.stage ? kNoDeck : kDeckTabs[tab];
        const int sub = deck.count ? std::clamp(studio_deck_page_[tab], 0, deck.count - 1) : -1;
        if (deck.count)
            studio_deck_page_[tab] = sub;
        float& body = deck.count ? studio_deck_body_[tab][sub]
                                 : (tab == 6 ? studio_weather_body_ : rail_body_height_[tab]);
        const float measured_body = body > 20.0f ? body : (deck.count ? deck.body : 40.0f);
        const float page_body = deck.count ? deck.body : measured_body;
        const float wanted = (kHandle + kBodyGap + std::max(40.0f, page_body) + pad) * s;
        const bool flip_below = strip_on && drawer_floor < 260.0f * s;
        const float below_top = dock_y + dock_h + 8.0f * s;
        const float max_h = flip_below ? std::max(140.0f * s, dh - below_top - 12.0f * s)
                                       : std::max(140.0f * s, drawer_floor - 12.0f * s);
        // Low-profile deck: a drawer never rises past kDeckCap, so the upper
        // half of the scene stays clear; any overflowing disclosure scrolls.
        constexpr float kDeckCap = 400.0f;
        const float cap_h = std::min(max_h, std::max(140.0f, kDeckCap) * s);
        const bool scroll = wanted > cap_h + .5f || (deck.count && measured_body > deck.body + 1.5f);
        const float drawer_h = std::round(std::min(wanted, cap_h));
        const float drawer_w = std::round(
            std::min((content + 2.0f * pad) * s + (scroll ? lane : 0.0f), dw - 24.0f * s));
        const float anchor = strip_on ? dock_x + dock_w * .5f : dw * .5f;
        const float drawer_x =
            std::round(std::clamp(anchor - drawer_w * .5f, 12.0f * s,
                                  std::max(12.0f * s, dw - 12.0f * s - drawer_w)));
        const float drawer_y =
            std::round(flip_below ? below_top : std::max(8.0f * s, drawer_floor - drawer_h));

        ImGui::SetNextWindowPos(ImVec2(drawer_x, drawer_y));
        ImGui::SetNextWindowSize(ImVec2(drawer_w, drawer_h));
        ImGui::Begin("##studio-up-drawer", nullptr, flags);
        ImGui::SetWindowFontScale(font_scale);
        auto* dl = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetWindowPos();
        const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
        glass(dl, rail_background_, a, b, s, 10.0f);
        hovered_studio |= ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        studio_rects_[4] = ImVec4(a.x, a.y, b.x, b.y);
        rail_drawer_rects_[1] = studio_rects_[4];

        // Handle bar: the rail glyph, drawer name, optional sub-tabs, ReShade, Esc and close.
        const float handle_cy = a.y + kHandle * .5f * s;
        if (tool)
            icon(dl, tool->glyph, ImVec2(a.x + (pad + 9.0f) * s, handle_cy), s,
                 t::U32(t::text_primary), 18.0f);
        static constexpr const char* kNames[7]{"Camera", "Follow", "Bone camera", "Look",
                                               "Export", "Campaths", "Weather"};
        k::PaintText(dl, k::Role::Title, kNames[tab],
                     ImVec2(a.x + (pad + 28.0f) * s, handle_cy - 9.0f * s), 18,
                     t::U32(t::text_primary));
        const float close_x = b.x - 12.0f * s - 26.0f * s;
        if (icon_button("##studio-drawer-close", Ico::Close, ImVec2(close_x, handle_cy - 13.0f * s),
                        s, "Close this drawer."))
            studio_drawer_tab_ = -1;
        const float esc_x = close_x - 8.0f * s - keycap_width("Esc") * s;
        keycap(dl, "Esc", ImVec2(esc_x, handle_cy - 10.0f * s), s);
        float right_limit = esc_x - 8.0f * s;
        const auto drawer_collab = editor_collab_snapshot();
        const bool drawer_view_only = !is_replay && drawer_collab && drawer_collab->view_only();
        if (drawer_view_only) {
            const float vw = badge_width("View only") * s;
            const float vx = right_limit - vw;
            badge(dl, "View only", ImVec2(vx, handle_cy - 9.0f * s), s,
                  tint(kCollabAmber, .26f), t::U32(t::text_primary));
            right_limit = vx - 8.0f * s;
            collab_frame_drawn().view_only_badge = true;
        }
        // Look's ReShade shortcut lives in the handle bar with the footer gone.
        if (tab == 3 && reshade_available()) {
            const float rs_w = std::ceil(k::TextWidth("ReShade menu") + 22.0f);
            const float rs_x = right_limit - rs_w * s - 2.0f * s;
            right_limit = rs_x - 8.0f * s;
            k::BeginRegion(ImVec2(rs_x, handle_cy - 15.0f * s), rs_w);
            f::Greyed viewer_rs(drawer_view_only);
            k::BeginRow(30, 0);
            if (k::Button("ReShade menu##studio-handle", rs_w, k::Btn::Quiet) && !drawer_view_only)
                rail_design_->send(EditorAction::ReShade);
            k::EndRow();
            k::EndRegion();
        }
        if (deck.count) {
            const float tabs_x =
                pad + 28.0f + std::ceil(k::TextWidth(kNames[tab], k::Role::Title)) + 14.0f;
            dl->AddRectFilled(ImVec2(a.x + (tabs_x - 1.0f) * s, a.y + 14.0f * s),
                              ImVec2(a.x + (tabs_x - 1.0f) * s + std::max(1.0f, s), a.y + 30.0f * s),
                              tint(t::border_default, .8f));
            const float tabs_origin_x = a.x + (tabs_x + 8.0f) * s;
            const float tabs_w = std::max(40.0f, (right_limit - tabs_origin_x) / s);
            k::BeginRegion(ImVec2(tabs_origin_x, a.y + 7.0f * s), tabs_w);
            k::BeginRow(30, 2);
            for (int page = 0; page < deck.count; ++page)
                if (k::Tab(deck.labels[page], studio_deck_page_[tab] == page) &&
                    studio_deck_page_[tab] != page)
                    studio_deck_page_[tab] = page;
            k::EndRow();
            k::EndRegion();
        }
        hairline(dl, a.x + s, b.x - s, a.y + kHandle * s, s);

        const float view_h = drawer_h - (kHandle + kBodyGap + pad) * s;
        const int previous_lite = lite_page_;
        if (tab < 5)
            lite_page_ = int(tab);
        const int previous_page = sandbox.page;
        struct DeckScope {
            OverlayPanel& p;
            int prev_lite;
            int prev_page;
            bool weather_tab;
            ~DeckScope() {
                p.studio_deck_sub_ = -1;
                p.studio_upward_drawer_ = false;
                p.studio_hide_footer_ = false;
                if (weather_tab) {
                    p.studio_hide_scene_tabs_ = p.studio_hide_titles_ = false;
                    p.rail_design_->sandbox.page = prev_page;
                }
                p.lite_page_ = prev_lite;
            }
        } deck_scope{*this, previous_lite, previous_page, tab == 6};
        studio_upward_drawer_ = true;
        studio_hide_footer_ = true;
        studio_deck_sub_ = deck.count ? studio_deck_page_[tab] : -1;
        if (tab == 6) {
            sandbox.page = 0;
            studio_hide_scene_tabs_ = studio_hide_titles_ = true;
            studio_inspector_only_ = false;
        }
        // Key each scroller per (drawer, sub-tab) so scroll offsets never bleed.
        char scroll_id[40];
        std::snprintf(scroll_id, sizeof(scroll_id), "##studio-up-scroll%u-%d", tab,
                      studio_deck_sub_);
        const float used = studio_embed_body(
            scroll_id, ImVec2(a.x + pad * s, a.y + (kHandle + kBodyGap) * s), content, view_h,
            scroll, [&](ImVec2 origin) {
                k::BeginRegion(origin, content);
                {
                    f::Greyed viewer_drawer(drawer_view_only);
                    draw_kara_drawer(state, tab, false);
                }
                // Soft edge dissolve into Kara's surface when a sub-tab scrolls.
                ImGuiWindow* view = ImGui::GetCurrentWindow();
                if (scroll && view->ScrollMax.y > 0.0f) {
                    auto* fade = view->DrawList;
                    ImVec4 surface = t::bg_surface;
                    surface.w = 1.0f;
                    const ImU32 solid = t::U32(surface);
                    surface.w = 0.0f;
                    const ImU32 clear = t::U32(surface);
                    const ImVec2 v0 = view->Pos;
                    const ImVec2 v1(view->Pos.x + content * s + 2.0f * s,
                                    view->Pos.y + view->Size.y);
                    const float band = 12.0f * s;
                    fade->PushClipRect(v0, v1, false);
                    if (view->Scroll.y > .5f)
                        fade->AddRectFilledMultiColor(v0, ImVec2(v1.x, v0.y + band), solid, solid,
                                                      clear, clear);
                    if (view->Scroll.y < view->ScrollMax.y - .5f)
                        fade->AddRectFilledMultiColor(ImVec2(v0.x, v1.y - band), v1, clear, clear,
                                                      solid, solid);
                    fade->PopClipRect();
                }
            });
        if (used > 20.0f) {
            if (deck.count && studio_deck_sub_ >= 0 && studio_deck_sub_ < 4)
                studio_deck_body_[tab][studio_deck_sub_] = used;
            else
                body = used;
        }
        ImGui::End();
    }

    // ---- 5. Quick Search & Settings modal ---------------------------------------------------------
    if (studio_palette_open_)
        draw_studio_palette(state);
    if (studio_settings_open_)
        draw_studio_settings(state);
    if (studio_collab_open_)
        draw_studio_collab(state);
    if (studio_fx_filter_open_)
        draw_studio_fx_filter(state);

    // Click on empty viewport closes upward drawer (keeps Left Outliner & Right Card open).
    if (studio_drawer_tab_ >= 0 && !hovered_studio && !ImGui::IsAnyItemHovered() &&
        !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
        ImGui::IsMouseClicked(0) && !sandbox_interaction_active() &&
        !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow)) {
        studio_drawer_tab_ = -1;
    }
}

// The 40 px Whisper Bar: Kara's glass, the drawer glyphs, a Play / Pause
// pill, a fixed-slot time readout, a kit-style scrub track and Full dock.
void OverlayPanel::draw_studio_whisper(const EditorSnapshot& state) {
    const SmallWindows small_windows;
    auto& d = *rail_design_;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x;
    const float dh = io.DisplaySize.y;
    const float bar_w = std::round(std::min(880.0f * s, dw - 24.0f * s));
    const float bar_h = std::round(40.0f * s);
    const float bar_x = std::round((dw - bar_w) * .5f);
    const float bar_y = std::round(dh - bar_h - 10.0f * s);
    const bool studio = studio_layout_active(state) && !rail_picker_mode_;

    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::SetNextWindowPos(ImVec2(bar_x, bar_y));
    ImGui::SetNextWindowSize(ImVec2(bar_w, bar_h));
    ImGui::Begin("##lite-timeline", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetWindowPos();
    const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
    glass(dl, rail_background_, a, b, s, 10.0f);
    const float cy = (a.y + b.y) * .5f;
    float x = a.x + 7.0f * s;

    // The drawers stay one click away while the dock is tucked.
    if (studio) {
        for (const Tool& tool : kTools) {
            if (tool.replay_only && state.stage)
                continue;
            ImGui::PushID(tool.tab);
            const bool on = studio_drawer_tab_ == tool.tab;
            if (icon_button("##whisper-tool", tool.glyph, ImVec2(x, cy - 13.0f * s), s, tool.tip,
                            26.0f, on, 17.0f))
                studio_drawer_tab_ = on ? -1 : tool.tab;
            ImGui::PopID();
            x += 28.0f * s;
        }
        if (icon_button("##whisper-search", Ico::Search, ImVec2(x, cy - 13.0f * s), s,
                        with_key("Quick Search", SceneKey::Search).c_str(), 26.0f,
                        studio_palette_open_)) {
            studio_palette_open_ = !studio_palette_open_;
            studio_palette_focus_ = true;
            studio_palette_cursor_ = 0;
            studio_palette_query_[0] = '\0';
        }
        x += 32.0f * s;
        dl->AddRectFilled(ImVec2(std::round(x), cy - 9.0f * s),
                          ImVec2(std::round(x) + std::max(1.0f, s), cy + 9.0f * s),
                          t::U32(t::border_default));
        x += 7.0f * s;
    } else {
        x += 3.0f * s;
    }

    const auto timeline = editor_scene_anim_snapshot();
    const sr::AnimClock clock = sr::anim_clock();
    const auto collab_snap = collab_tl_.mirroring ? editor_collab_snapshot() : nullptr;
    const CollabPeer* mirror_peer =
        collab_snap && collab_snap->mirroring_timeline()
            ? collab_snap->find(collab_snap->follow_peer_id)
            : nullptr;
    const bool mirroring = mirror_peer != nullptr;
    const float duration =
        mirroring && mirror_peer->duration_s > 0.0f
            ? mirror_peer->duration_s
            : (timeline ? timeline->duration : anim::kDurationDefault);
    const bool playing_shown = mirroring ? mirror_peer->playing() : clock.playing;
    const double now = clock.active ? clock.time : (timeline ? double(timeline->playhead) : 0.0);

    // Play / Pause: Kara's primary button, as a glyph (read-only while mirroring a peer).
    {
        const ImVec2 p0(x, cy - 13.0f * s), p1(x + 34.0f * s, cy + 13.0f * s);
        const Press play = press("##whisper-play", p0, ImVec2(p1.x - p0.x, p1.y - p0.y));
        dl->AddRectFilled(p0, p1,
                          t::U32(mirroring      ? t::button_default
                                 : play.held    ? t::accent_pressed
                                 : play.hovered ? t::accent_hover
                                                : t::accent_default),
                          4.0f * s);
        icon(dl, playing_shown ? Ico::Pause : Ico::Play, ImVec2((p0.x + p1.x) * .5f, cy), s,
             t::U32(mirroring ? t::text_muted : t::text_on_accent));
        if (play.clicked && !mirroring)
            sr::set_anim_playing(!clock.playing);
        if (play.hovered)
            k::ShowTooltip(mirroring ? "Viewing followed peer's timeline — click Stop to control playback."
                                     : (clock.playing ? "Pause the Anim timeline." : "Play the Anim timeline."));
        x = p1.x + 12.0f * s;
    }

    // Time: the running value right-aligned in a fixed slot, so nothing
    // jitters while it counts.
    {
        char current[24], total[24];
        std::snprintf(current, sizeof(current), "%.2f", now);
        std::snprintf(total, sizeof(total), "/ %.2f s", double(duration));
        const float slot = std::ceil(k::TextWidth("000.00", k::Role::BodyMedium)) * s;
        const float current_w = k::TextWidth(current, k::Role::BodyMedium) * s;
        k::PaintText(dl, k::Role::BodyMedium, current,
                     ImVec2(x + std::max(0.0f, slot - current_w), cy - 9.0f * s), 18,
                     t::U32(t::text_primary));
        x += slot + 5.0f * s;
        k::PaintText(dl, k::Role::Body, total, ImVec2(x, cy - 9.0f * s), 18,
                     t::U32(t::text_muted));
        x += std::ceil(k::TextWidth("/ 000.00 s", k::Role::Body)) * s + 12.0f * s;
    }

    // Full dock, flush right.
    char whisper_key[32]{};
    scene_key_text(SceneKey::Whisper, whisper_key, sizeof(whisper_key));
    Pill expand;
    expand.glyph = Ico::ChevronUp;
    expand.label = "Full dock";
    expand.key = whisper_key;
    expand.filled = true;
    const float expand_x = b.x - 7.0f * s - pill_width(expand) * s;
    if (pill("##whisper-expand", expand, ImVec2(expand_x, cy - 13.0f * s), s,
             "Open the full timeline dock."))
        anim_whisper_ = false;

    // Scrub track: the kit slider's 4 px track, accent fill and 12 px thumb.
    const float track_x0 = x + 6.0f * s;
    const float track_x1 = expand_x - 18.0f * s;
    if (track_x1 > track_x0 + 40.0f * s) {
        const float track_w = track_x1 - track_x0;
        const Press scrub = press("##whisper-scrub", ImVec2(track_x0 - 6.0f * s, cy - 11.0f * s),
                                  ImVec2(track_w + 12.0f * s, 22.0f * s));
        const float fraction =
            duration > 1e-4f ? std::clamp(float(now / double(duration)), 0.0f, 1.0f) : 0.0f;
        const float thumb = track_x0 + track_w * fraction;
        dl->AddRectFilled(ImVec2(track_x0, cy - 2.0f * s), ImVec2(track_x1, cy + 2.0f * s),
                          t::U32(t::button_default), 2.0f * s);
        if (thumb > track_x0)
            dl->AddRectFilled(ImVec2(track_x0, cy - 2.0f * s), ImVec2(thumb, cy + 2.0f * s),
                              t::U32(t::accent_default), 2.0f * s);
        if (!state.stage) {
            EditorLiteReplayInfo rinfo{};
            if (const auto dws = editor_demo_workspace_snapshot();
                dws && dws->available() && dws->complete() && editor_lite_replay_info(rinfo) &&
                rinfo.total_ticks > 1) {
                const float lo = std::clamp(float(dws->in_tick) / float(rinfo.total_ticks), 0.0f, 1.0f);
                const float hi = std::clamp(float(dws->out_tick) / float(rinfo.total_ticks), lo, 1.0f);
                const ImU32 col = dws->loop_on()
                                      ? t::U32(t::accent_default)
                                      : ImGui::ColorConvertFloat4ToU32(ImVec4(
                                            t::text_muted.x, t::text_muted.y, t::text_muted.z, 0.45f));
                dl->AddRectFilled(ImVec2(track_x0 + track_w * lo, cy + 4.0f * s),
                                  ImVec2(std::max(track_x0 + track_w * hi, track_x0 + track_w * lo + 2.0f * s),
                                         cy + 7.0f * s),
                                  col, 1.5f * s);
            }
        }
        dl->AddCircleFilled(ImVec2(thumb, cy), (scrub.hovered || scrub.held ? 6.5f : 6.0f) * s,
                            t::U32(t::text_primary), 32);
        if (scrub.held && !mirroring && duration > 1e-4f) {
            const double seek =
                std::clamp(double((io.MousePos.x - track_x0) / track_w) * double(duration), 0.0,
                           double(duration));
            CameraPose p{};
            p[0] = 1;
            p[1] = seek;
            d.send(EditorAction::SceneAnimTimeline, 0, &p);
        }
    }
    ImGui::End();
}

// Quick Search: a dimmed stage and one glass card with Kara's field, an
// icon per row and the live shortcut chips on the right.
void OverlayPanel::draw_studio_palette(const EditorSnapshot& state) {
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x;
    const float dh = io.DisplaySize.y;
    const bool studio = studio_layout_active(state) && !rail_picker_mode_;

    struct Entry {
        std::string title, sub, key;
        Ico glyph;
        int kind; // 0 drawer, 1 action, 2 object, 3 replay bookmark
        int arg;
        std::uint32_t dot = 0; // 0xRRGGBB + 1 << 24: a colour dot beside the title
    };
    std::vector<Entry> items;
    auto push = [&](Ico glyph, const char* title, const char* sub, int kind, int arg,
                    const char* key = "") {
        if (icontains(title, studio_palette_query_) || icontains(sub, studio_palette_query_))
            items.push_back({title, sub, key, glyph, kind, arg, 0});
    };
    char outliner_key[32]{}, whisper_key[32]{}, drop_key[32]{}, layout_key[32]{},
        settings_key[32]{};
    scene_key_text(SceneKey::Outliner, outliner_key, sizeof(outliner_key));
    scene_key_text(SceneKey::Whisper, whisper_key, sizeof(whisper_key));
    scene_key_text(SceneKey::Drop, drop_key, sizeof(drop_key));
    scene_key_text(SceneKey::StudioLayout, layout_key, sizeof(layout_key));
    scene_key_text(SceneKey::Settings, settings_key, sizeof(settings_key));
    push(Ico::Camera, "Camera", "Stage and shot, cinematography, free camera", 0, 0);
    if (studio || !state.stage)
        push(Ico::Look, "Look",
             studio ? "Depth of field, particles, scene appearance, post-processing"
                    : "Depth of field, scene appearance, post-processing",
             0, 3);
    // Stage FX drawer (tab 8).
    if (!studio && state.stage)
        push(Ico::Plume, "FX", "Live FX filter, ambient particles, Stage FX", 0, int(kRailTabFx));
    if (studio || state.stage)
        push(Ico::Weather, "Weather", "Wind, precipitation, ground and haze, sky, lens", 0,
             studio ? 6 : int(kRailTabWeather));
    if (!studio && state.stage)
        push(Ico::Rig, "Rig", "Pose, clips, limb IK, cloth, and appearance", 0, int(kRailTabRig));
    push(Ico::Export, "Export", "Video, capture layers, stills, camera files", 0, 4);
    if (studio || !state.stage)
        push(Ico::Bone, "Bone camera",
             state.stage ? "Ride a Stage hero's bone for a set duration"
                         : "Ride a player's bone (Replay)",
             0, 2);
    if (!state.stage) {
        push(Ico::Follow, "Follow", "Follow a player (Replay)", 0, 1);
        push(Ico::Campaths, "Campaths", "Saved camera keyframes (Replay)", 0, 5);
    }
    if (studio || state.stage) {
        push(Ico::Outliner, studio ? "Scene Outliner" : "Scene",
             studio ? "Show or hide the hierarchy" : "Open or close the Scene drawer", 1, 0,
             outliner_key);
        push(Ico::Library, "Library", "Open or close the Asset browser", 1, 1);
    }
    push(Ico::Dock, studio ? "Whisper Bar" : "Collapse timeline",
         studio ? "Tuck the timeline into a 40 px bar, or bring it back"
                : "Collapse the timeline bar to its tabs, or expand it",
         1, 2, whisper_key);
    if (studio || state.stage) {
        push(Ico::Focus, "Anim focus", "Show only the selected object's timeline lanes, or all", 1,
             3);
        push(Ico::Drop, "Drop to surface", "Land the selected objects on what is below them", 1, 4,
             drop_key);
    }
    push(Ico::Save, "Save shot", "Cameras, scene, rig poses and the Anim timeline", 1, 5,
         "Ctrl+S");
    if (studio || state.stage)
        push(Ico::Deselect, "Clear selection", "Deselect and free the right edge", 1, 6);
    push(Ico::Settings, "Settings",
         "Gizmo size, constant screen-space gizmos, viewport preferences", 1, 8, settings_key);
    push(Ico::Monitor, pip_.open ? "Close camera preview" : "Camera preview",
         "A floating monitor of the Master Shot, any camera or key", 1, 22);
    {
        // Live FX filter: the card (Studio) or the FX drawer (Classic), and its
        // two one-shot switches while the filter can change.
        char fx_key[32]{};
        scene_key_text(SceneKey::FxFilter, fx_key, sizeof(fx_key));
        push(Ico::Plume, "FX filter", "Mute, solo or hide particle effects, live and in exports",
             1, 13, fx_key);
        const auto fx_pal = editor_fx_filter_snapshot();
        const auto collab_pal = editor_collab_snapshot();
        const bool fx_editable =
            fx_pal && fx_pal->available() && !state.playing &&
            !editor_recording_locks_cameras(editor_recording_status().state) &&
            !(collab_pal && collab_pal->view_only());
        if (fx_editable) {
            const bool hidden = fx_pal->hide_all();
            push(hidden ? Ico::Eye : Ico::EyeOff,
                 hidden ? "Show all particles" : "Hide all particles",
                 hidden ? "Bring every particle effect back"
                        : "Hide every particle effect (saved with the shot)",
                 1, 14);
            push(Ico::Close, "Reset FX filters", "Clear every mute, the solo and Hide all", 1, 15);
        }
    }
    // B-12 replay loop region and bookmarks (Replay only).
    const auto loop_pal = state.stage ? nullptr : editor_demo_workspace_snapshot();
    const bool loop_pal_on = loop_pal && loop_pal->available();
    EditorLiteReplayInfo loop_info{};
    const bool loop_rate = editor_lite_replay_info(loop_info) && loop_info.tick_rate > 1.0 &&
                           std::isfinite(loop_info.tick_rate);
    auto loop_mmss = [&](std::uint32_t tick, char* out, std::size_t cap) {
        const double secs = loop_rate ? double(tick) / loop_info.tick_rate : 0.0;
        const long long total = static_cast<long long>(std::floor(secs + 0.5));
        if (total >= 3600)
            std::snprintf(out, cap, "%lld:%02lld:%02lld", total / 3600, (total % 3600) / 60,
                          total % 60);
        else
            std::snprintf(out, cap, "%02lld:%02lld", total / 60, total % 60);
    };
    if (loop_pal_on) {
        const bool editable = !loop_pal->read_only() && !state.playing &&
                              !editor_recording_locks_cameras(editor_recording_status().state);
        char toggle_key[32]{}, in_key[32]{}, out_key[32]{}, clear_key[32]{}, mark_key[32]{};
        replay_key_label(ReplayKey::LoopToggle, toggle_key, sizeof(toggle_key));
        replay_key_label(ReplayKey::LoopIn, in_key, sizeof(in_key));
        replay_key_label(ReplayKey::LoopOut, out_key, sizeof(out_key));
        replay_key_label(ReplayKey::LoopClear, clear_key, sizeof(clear_key));
        replay_key_label(ReplayKey::AddMarker, mark_key, sizeof(mark_key));
        char sub[96];
        if (loop_pal->complete()) {
            char a[24], b2[24];
            loop_mmss(loop_pal->in_tick, a, sizeof(a));
            loop_mmss(loop_pal->out_tick, b2, sizeof(b2));
            std::snprintf(sub, sizeof(sub), "%s - %s \xC2\xB7 %s", a, b2,
                          loop_pal->loop_held() ? "held" : loop_pal->loop_on() ? "on" : "off");
        } else {
            std::snprintf(sub, sizeof(sub), "Set In ([) and Out (]) first");
        }
        if (editable) {
            push(Ico::Play, "Loop region", sub, 1, 16, toggle_key);
            push(Ico::Jump, "Set loop In here", "Mark the loop's start at the playhead", 1, 17,
                 in_key);
            push(Ico::Jump, "Set loop Out here", "Mark the loop's end at the playhead", 1, 18,
                 out_key);
            if (loop_pal->has_in() || loop_pal->has_out())
                push(Ico::Close, "Clear loop region", "Forget In, Out and the loop", 1, 19,
                     clear_key);
            if (loop_pal->marker_count < demo_workspace_wire::kMaxMarkers)
                push(Ico::Plus, "Add bookmark here", "Bookmark the playhead in this replay", 1, 20,
                     mark_key);
        }
        if (loop_pal->resume() && !state.playing && !state.attach_preview) {
            char title[48], at[24];
            loop_mmss(loop_pal->resume_tick, at, sizeof(at));
            std::snprintf(title, sizeof(title), "Resume at %s", at);
            push(Ico::Play, title, "Pick up this replay where you left off", 1, 21);
        }
        // One row per bookmark: typing any part of its name finds it, Enter jumps.
        if (!state.playing && !state.attach_preview)
            for (std::uint32_t i = 0;
                 i < loop_pal->marker_count && i < demo_workspace_wire::kMaxMarkers; ++i) {
                const auto& m = loop_pal->markers[i];
                char at[24], msub[64];
                loop_mmss(m.tick, at, sizeof(at));
                std::snprintf(msub, sizeof(msub), "Bookmark \xC2\xB7 %s \xC2\xB7 tick %u", at,
                              m.tick);
                const std::size_t before = items.size();
                push(Ico::Jump, m.label[0] ? m.label : "Bookmark", msub, 3, int(i));
                if (items.size() > before)
                    items.back().dot =
                        demo_workspace_wire::kMarkerRgb[m.color < 8 ? m.color : 0] | (1u << 24);
            }
    }
    if (state.stage)
        push(Ico::People, "Stage Collab",
             "Collab: host or join a room, see who is here, workshop controls", 1, 12);
    const auto rec_pal = editor_recording_status();
    if (editor_recording_locks_cameras(rec_pal.state) &&
        rec_pal.state != video::State::finalizing)
        push(Ico::Export, "Finish recording", "Stop and save the active video recording", 1, 11);
    push(Ico::Close, "Stop / restore", "Release camera control and restore game view", 1, 9,
         "Backspace");
    push(Ico::Dock, "Console", "Toggle the Deadlock developer console", 1, 10, "F7");
    const auto scene_ptr = editor_scene_sandbox_snapshot();
    const unsigned scene_count =
        scene_ptr ? std::min<unsigned>(scene_ptr->count, unsigned(ss::kMaxItems)) : 0u;
    for (unsigned i = 0; i < scene_count; ++i) {
        const ss::Item& item = scene_ptr->items[i];
        push(item_icon(item), item_display_name(item), "Select in the scene", 2, int(i),
             item_kind_label(item));
    }

    const int count = int(items.size());
    studio_palette_cursor_ = count ? std::clamp(studio_palette_cursor_, 0, count - 1) : 0;
    if (count && ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
        studio_palette_cursor_ = (studio_palette_cursor_ + 1) % count;
        studio_palette_scroll_ = true;
    }
    if (count && ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
        studio_palette_cursor_ = (studio_palette_cursor_ + count - 1) % count;
        studio_palette_scroll_ = true;
    }

    auto run_entry = [&](const Entry& e) {
        studio_palette_open_ = false;
        if (e.kind == 0) {
            if (studio)
                studio_drawer_tab_ = e.arg;
            else
                open_rail_tab(unsigned(e.arg), true);
        } else if (e.kind == 1) {
            if (e.arg == 0) {
                if (studio)
                    studio_outliner_open_ = !studio_outliner_open_;
                else if (rail_mode_ == 1 && rail_selected_ == int(kRailTabScene))
                    rail_selected_ = -1;
                else
                    open_rail_tab(kRailTabScene, true);
            } else if (e.arg == 1) {
                if (studio) {
                    if (studio_library_open_) {
                        studio_library_open_ = false;
                        studio_card_h_[0] = 0.0f;
                        sandbox.swap_index = ~0u;
                        sandbox.swap_uid = 0;
                    } else {
                        studio_library_open_ = true;
                        sandbox.page = 1;
                        d.send(EditorAction::SceneSandboxActive, 1);
                        d.send(EditorAction::SceneSandboxPrewarm, 0);
                    }
                } else {
                    open_rail_tab(kRailTabLibrary, true);
                    sandbox.page = 1;
                    d.send(EditorAction::SceneSandboxActive, 1);
                    d.send(EditorAction::SceneSandboxPrewarm, 0);
                }
            } else if (e.arg == 2) {
                if (studio)
                    anim_whisper_ = !anim_whisper_;
                else
                    d.bar_collapsed = !d.bar_collapsed;
            } else if (e.arg == 3) {
                anim_focus_selected_ = !anim_focus_selected_;
            } else if (e.arg == 4) {
                if (sandbox.selected < scene_count)
                    sandbox.drop_to_surface_req = true;
            } else if (e.arg == 5) {
                d.send(EditorAction::SaveShot, 0);
            } else if (e.arg == 6) {
                // As the inspector's X: hold the deselect until it is published.
                sandbox.selected = ~0u;
                sandbox.multi_select_mask = 0;
                sandbox.select_pending = true;
                sandbox.select_pending_seq = scene_ptr ? scene_ptr->sequence : 0;
                sandbox.select_pending_until = ImGui::GetTime() + 1.0;
                d.send(EditorAction::SceneSandboxSelect, -1);
            } else if (e.arg == 7) {
                set_studio_layout(!studio_layout_active(state));
            } else if (e.arg == 8) {
                studio_settings_open_ = true;
                studio_settings_focus_ = true;
            } else if (e.arg == 9) {
                d.send(EditorAction::Stop);
            } else if (e.arg == 10) {
                d.send(EditorAction::Console, state.owner == EditorOwner::Console ? 0.0 : 1.0);
            } else if (e.arg == 11) {
                d.send(EditorAction::StopVideo);
            } else if (e.arg == 12) {
                set_studio_collab_open(true);
            } else if (e.arg == 13) {
                if (studio) {
                    set_studio_fx_filter_open(true);
                } else {
                    open_rail_fx_drawer();
                }
            } else if (e.arg == 14) {
                const auto fx_now = editor_fx_filter_snapshot();
                d.send(EditorAction::SetFxHideAll, fx_now && fx_now->hide_all() ? 0.0 : 1.0);
            } else if (e.arg == 15) {
                d.send(EditorAction::ResetFxFilter, 0.0);
            } else if (e.arg == 22) {
                toggle_pip();
            } else if (e.arg >= 16 && e.arg <= 21 && loop_pal_on) {
                const double tick = double(replay_loop_cursor_tick(state));
                if (e.arg == 16) {
                    d.send(EditorAction::ToggleLoopRegion, 2.0);
                } else if (e.arg == 17) {
                    d.send(EditorAction::SetLoopIn, tick);
                } else if (e.arg == 18) {
                    d.send(EditorAction::SetLoopOut, tick);
                } else if (e.arg == 19) {
                    d.send(EditorAction::ClearLoopRegion, 0.0);
                } else if (e.arg == 20) {
                    CameraPose pose{};
                    d.send(EditorAction::SetDemoMarker, tick, &pose);
                } else if (loop_pal->resume()) {
                    d.send(EditorAction::SeekReplayTick, double(loop_pal->resume_tick));
                    d.send(EditorAction::DismissDemoResume, 0.0);
                }
            }
        } else if (e.kind == 3 && loop_pal_on &&
                   unsigned(e.arg) < std::min(loop_pal->marker_count,
                                              demo_workspace_wire::kMaxMarkers)) {
            d.send(EditorAction::SeekReplayTick, double(loop_pal->markers[e.arg].tick));
        } else if (e.kind == 2 && unsigned(e.arg) < scene_count) {
            sandbox.selected = unsigned(e.arg);
            sandbox.multi_select_mask = unsigned(e.arg) < 64u ? (1ull << e.arg) : 0ull;
            d.send(EditorAction::SceneSandboxSelect, e.arg);
        }
    };
    if (count && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                  ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
        run_entry(items[std::size_t(studio_palette_cursor_)]);
        return;
    }

    constexpr float kTop = 50.0f, kRow = 44.0f, kFoot = 34.0f, kListPad = 6.0f;
    const float card_w = std::round(std::min(560.0f * s, dw - 32.0f * s));
    const float card_y = std::round(std::min(118.0f * s, dh * .14f));
    const float list_room = std::max(kRow * s, dh - card_y - (kTop + kFoot + 2 * kListPad + 60.0f) * s);
    const float list_wanted = (count ? float(count) * kRow : 56.0f) * s;
    const float list_h = std::min({list_wanted, 8.0f * kRow * s, list_room});
    const float card_h = std::round((kTop + 2 * kListPad + kFoot) * s + list_h);
    const ImVec2 ca(std::round((dw - card_w) * .5f), card_y);
    const ImVec2 cb(ca.x + card_w, ca.y + card_h);

    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(dw, dh));
    if (studio_palette_focus_)
        ImGui::SetNextWindowFocus();
    ImGui::Begin("##studio-palette", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    auto* dl = ImGui::GetWindowDrawList();
    // The stage dims behind the card; a click on the dim closes the palette.
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(dw, dh), tint(t::bg_window, .6f));
    k::DropShadow(dl, ImRect(ca, cb), 10.0f, ImVec4(0, 0, 0, .55f), 44.0f, 16.0f);
    glass(dl, rail_background_, ca, cb, s, 10.0f);
    studio_rects_[5] = ImVec4(ca.x, ca.y, cb.x, cb.y);
    rail_drawer_rects_[2] = ImVec4(0, 0, dw, dh);
    if (ImGui::IsMouseClicked(0) && !ImRect(ca, cb).Contains(io.MousePos) &&
        !studio_palette_focus_) {
        studio_palette_open_ = false;
        ImGui::End();
        return;
    }

    // Search bar.
    const float esc_w = keycap_width("Esc") * s;
    const bool was_empty = studio_palette_query_[0] == 0;
    if (search_field("##studio-palette-query", studio_palette_query_,
                     int(sizeof(studio_palette_query_)),
                     ImRect(ImVec2(ca.x + 6.0f * s, ca.y + 10.0f * s),
                            ImVec2(cb.x - 24.0f * s - esc_w, ca.y + 40.0f * s)),
                     s, "Jump to an object, open a drawer or run an action", false,
                     &studio_palette_focus_) ||
        was_empty != (studio_palette_query_[0] == 0)) {
        studio_palette_cursor_ = 0;
        studio_palette_scroll_ = true;
    }
    keycap(dl, "Esc", ImVec2(cb.x - 14.0f * s - esc_w, ca.y + 15.0f * s), s);
    hairline(dl, ca.x + s, cb.x - s, ca.y + kTop * s, s);

    // Results.
    const ImVec2 list_at(ca.x + kListPad * s, ca.y + (kTop + kListPad) * s);
    const bool list_scrolls = list_wanted > list_h + .5f;
    ImGui::SetCursorScreenPos(list_at);
    ImGui::BeginChild("##studio-palette-list", ImVec2(card_w - 2 * kListPad * s, list_h),
                      ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground |
                          (list_scrolls ? 0 : ImGuiWindowFlags_NoScrollbar));
    auto* rdl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float row_w = ImGui::GetContentRegionAvail().x - (list_scrolls ? 4.0f * s : 0.0f);
    const bool pointer_moved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
    int run = -1;
    if (!count) {
        k::PaintText(rdl, k::Role::Body, "Nothing matches.",
                     ImVec2(origin.x + 10.0f * s, origin.y + 10.0f * s), 18,
                     t::U32(t::text_muted));
        k::PaintText(rdl, k::Role::Small, "Try a drawer, an action or an object's name.",
                     ImVec2(origin.x + 10.0f * s, origin.y + 29.0f * s), 16, t::U32(t::text_dim));
    }
    for (int i = 0; i < count; ++i) {
        const Entry& e = items[std::size_t(i)];
        const ImVec2 p0(origin.x, origin.y + float(i) * kRow * s);
        const ImVec2 p1(p0.x + row_w, p0.y + (kRow - 2.0f) * s);
        ImGui::PushID(i);
        const Press row = press("##row", p0, ImVec2(row_w, (kRow - 2.0f) * s));
        ImGui::PopID();
        if (row.hovered && pointer_moved)
            studio_palette_cursor_ = i;
        if (row.clicked)
            run = i;
        const bool current = i == studio_palette_cursor_;
        if (current) {
            rdl->AddRectFilled(p0, p1, t::U32(t::list_selected), 5.0f * s);
            rdl->AddRectFilled(ImVec2(p0.x, p0.y + 9.0f * s),
                               ImVec2(p0.x + 3.0f * s, p1.y - 9.0f * s),
                               t::U32(t::text_primary), 1.5f * s);
            if (studio_palette_scroll_) {
                ImGui::SetCursorScreenPos(p0);
                ImGui::Dummy(ImVec2(1.0f, (kRow - 2.0f) * s));
                ImGui::SetScrollHereY(.5f);
            }
        } else if (row.hovered) {
            rdl->AddRectFilled(p0, p1, t::U32(t::list_hover), 5.0f * s);
        }
        const float cy = (p0.y + p1.y) * .5f;
        const ImVec2 box(p0.x + 10.0f * s, cy - 14.0f * s);
        rdl->AddRectFilled(box, ImVec2(box.x + 28.0f * s, box.y + 28.0f * s),
                           current ? t::U32(t::button_default) : t::U32(t::bg_field),
                           6.0f * s);
        icon(rdl, e.glyph, ImVec2(box.x + 14.0f * s, cy), s,
             t::U32(current ? t::text_primary : t::text_muted));
        float right = p1.x - 12.0f * s;
        if (!e.key.empty()) {
            if (e.kind == 2) {
                right -= badge_width(e.key.c_str()) * s;
                badge(rdl, e.key.c_str(), ImVec2(right, cy - 9.0f * s), s,
                      t::U32(t::button_default), t::U32(t::text_muted));
            } else {
                right -= keycap_width(e.key.c_str()) * s;
                keycap(rdl, e.key.c_str(), ImVec2(right, cy - 10.0f * s), s);
            }
            right -= 10.0f * s;
        }
        float text_x = box.x + 38.0f * s;
        if (e.dot) {
            // A bookmark's colour dot ahead of its title.
            const std::uint32_t rgb = e.dot & 0xFFFFFFu;
            rdl->AddCircleFilled(ImVec2(text_x + 4.0f * s, cy - 8.0f * s), 4.0f * s,
                                 IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 255));
            text_x += 14.0f * s;
        }
        const float text_room = std::max(40.0f, (right - text_x) / s);
        k::PaintText(rdl, k::Role::BodyMedium,
                     fit_text(e.title.c_str(), text_room, k::Role::BodyMedium).c_str(),
                     ImVec2(text_x, cy - 17.0f * s), 18,
                     t::U32(current || row.hovered ? t::text_primary : t::text_muted));
        k::PaintText(rdl, k::Role::Small,
                     fit_text(e.sub.c_str(), text_room, k::Role::Small).c_str(),
                     ImVec2(text_x, cy + 1.0f * s), 16, t::U32(t::text_dim));
    }
    studio_palette_scroll_ = false;
    if (count) {
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(ImVec2(1.0f, list_wanted));
    }
    ImGui::EndChild();

    // Footer: the three keys that drive the list.
    const float foot_y = cb.y - kFoot * s;
    hairline(dl, ca.x + s, cb.x - s, foot_y, s);
    {
        float x = ca.x + 14.0f * s;
        const float chip_y = foot_y + 7.0f * s;
        auto hint = [&](const char* keys, const char* text) {
            keycap(dl, keys, ImVec2(x, chip_y), s);
            x += (keycap_width(keys) + 6.0f) * s;
            k::PaintText(dl, k::Role::Small, text, ImVec2(x, chip_y + 2.0f * s), 16,
                         t::U32(t::text_dim));
            x += (std::ceil(k::TextWidth(text, k::Role::Small)) + 14.0f) * s;
        };
        hint("Up", "");
        x -= 16.0f * s;
        hint("Down", "Navigate");
        hint("Enter", "Run");
        hint("Esc", "Close");
        char total[32];
        std::snprintf(total, sizeof(total), "%d result%s", count, count == 1 ? "" : "s");
        const float total_w = k::TextWidth(total, k::Role::Small) * s;
        k::PaintText(dl, k::Role::Small, total, ImVec2(cb.x - 14.0f * s - total_w, chip_y + 2.0f * s),
                     16, t::U32(t::text_dim));
    }
    ImGui::End();
    if (run >= 0)
        run_entry(items[std::size_t(run)]);
}

// In-Game Settings modal (Ctrl+, or Quick Search): Kara glass card over the
// dimmed stage matching Quick Search's framing, typography and close gestures.
void OverlayPanel::draw_studio_settings(const EditorSnapshot&) {
    if (!rail_design_)
        return;
    auto& sandbox = rail_design_->sandbox;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x;
    const float dh = io.DisplaySize.y;

    constexpr float kHead = 48.0f, kFoot = 40.0f, kCardPad = 20.0f;
    const float card_w = std::round(std::min(460.0f * s, dw - 32.0f * s));
    const float body_h = 222.0f;
    const float card_h = std::round((kHead + body_h + kFoot) * s);
    const ImVec2 ca(std::round((dw - card_w) * .5f),
                    std::round(std::min(136.0f * s, (dh - card_h) * .35f)));
    const ImVec2 cb(ca.x + card_w, ca.y + card_h);

    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(dw, dh));
    if (studio_settings_focus_)
        ImGui::SetNextWindowFocus();
    ImGui::Begin("##studio-settings", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    auto* dl = ImGui::GetWindowDrawList();

    // Dimmed backdrop; clicking outside closes the modal just like Quick Search.
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(dw, dh), tint(t::bg_window, .6f));
    k::DropShadow(dl, ImRect(ca, cb), 10.0f, ImVec4(0, 0, 0, .55f), 44.0f, 16.0f);
    glass(dl, rail_background_, ca, cb, s, 10.0f);
    studio_rects_[5] = ImVec4(ca.x, ca.y, cb.x, cb.y);
    rail_drawer_rects_[2] = ImVec4(0, 0, dw, dh);
    if (ImGui::IsMouseClicked(0) && !ImRect(ca, cb).Contains(io.MousePos) &&
        !studio_settings_focus_) {
        studio_settings_open_ = false;
        ImGui::End();
        return;
    }
    studio_settings_focus_ = false;

    // Header: title, shortcut chip, Esc + Close.
    const float head_cy = ca.y + kHead * .5f * s;
    k::PaintText(dl, k::Role::Title, "Settings",
                 ImVec2(ca.x + kCardPad * s, head_cy - 9.0f * s), 18, t::U32(t::text_primary));
    char key_text[32]{};
    scene_key_text(SceneKey::Settings, key_text, sizeof(key_text));
    if (key_text[0]) {
        const float kx =
            ca.x + (kCardPad + std::ceil(k::TextWidth("Settings", k::Role::Title)) + 10.0f) * s;
        keycap(dl, key_text, ImVec2(kx, head_cy - 10.0f * s), s);
    }
    const float close_x = cb.x - 14.0f * s - 26.0f * s;
    if (icon_button("##studio-settings-close", Ico::Close, ImVec2(close_x, head_cy - 13.0f * s), s,
                    "Close Settings (Esc).")) {
        studio_settings_open_ = false;
        ImGui::End();
        return;
    }
    hairline(dl, ca.x + s, cb.x - s, ca.y + kHead * s, s);

    // Body: Viewport Gizmos settings in Kara's exact slider + checkbox rhythm.
    const float inner_w = card_w / s - 2.0f * kCardPad;
    k::BeginRegion(ImVec2(ca.x + kCardPad * s, ca.y + (kHead + 16.0f) * s), inner_w);
    k::SectionTitle("Viewport gizmos");
    k::VGap(12);
    bool settings_changed = false;
    {
        float pct = std::round(std::clamp(sandbox.gizmo_scale, 0.5f, 2.0f) * 100.0f);
        auto opts = f::Resets(100.0f);
        opts.snapStep = 10.0f;
        const auto e = f::SliderLine("3D gizmos & rings##studio-gizmo-size", &pct, 50.0f, 200.0f,
                                     "%.0f %%", 122, 0, opts);
        if (e.changed || e.released) {
            sandbox.gizmo_scale = std::clamp(pct / 100.0f, 0.5f, 2.0f);
            if (e.released)
                settings_changed = true;
        }
    }
    k::VGap(10);
    {
        float pct = std::round(std::clamp(sandbox.bone_dot_scale, 0.5f, 2.0f) * 100.0f);
        auto opts = f::Resets(100.0f);
        opts.snapStep = 10.0f;
        const auto e = f::SliderLine("Bone dots & IK##studio-bone-size", &pct, 50.0f, 200.0f,
                                     "%.0f %%", 122, 0, opts);
        if (e.changed || e.released) {
            sandbox.bone_dot_scale = std::clamp(pct / 100.0f, 0.5f, 2.0f);
            if (e.released)
                settings_changed = true;
        }
    }
    k::VGap(12);
    if (k::Checkbox("Constant screen-space size##studio-gizmo-const",
                    &sandbox.gizmo_constant_screen))
        settings_changed = true;
    k::VGap(6);
    f::Wrapped("Off by default: gizmos, bone rings and dots scale naturally in 3D space. Turn on "
               "to lock them to a steady size on screen as you zoom.",
               t::text_dim, k::Role::Small);
    k::VGap(12);
    if (k::Checkbox("Shape rig bone controls##studio-shape-rig", &sandbox.rig_shape_controls))
        settings_changed = true;
    k::ItemTooltip("Wrap major character bones (pelvis, spine, head, hands, feet) in color-coded "
                   "3D wireframe control shapes for faster picking.");
    k::EndRegion();

    // Footer: Reset defaults + Esc keycap.
    const float foot_y = cb.y - kFoot * s;
    hairline(dl, ca.x + s, cb.x - s, foot_y, s);
    const bool modified = std::abs(sandbox.gizmo_scale - 1.0f) > 0.005f ||
                          std::abs(sandbox.bone_dot_scale - 1.0f) > 0.005f ||
                          sandbox.gizmo_constant_screen || sandbox.rig_shape_controls;
    k::BeginRegion(ImVec2(ca.x + kCardPad * s, foot_y + 5.0f * s), inner_w);
    k::BeginRow(30, 8);
    if (k::Button("Reset defaults##studio-settings-reset", 132, k::Btn::Secondary, !modified)) {
        sandbox.gizmo_scale = 1.0f;
        sandbox.bone_dot_scale = 1.0f;
        sandbox.gizmo_constant_screen = false;
        sandbox.rig_shape_controls = false;
        settings_changed = true;
    }
    if (settings_changed)
        viewport_settings_save(sandbox);
    k::EndRow();
    k::EndRegion();
    {
        const float esc_w = keycap_width("Esc") * s;
        const float close_lbl_w = std::ceil(k::TextWidth("Close", k::Role::Small)) * s;
        const float chip_y = foot_y + 10.0f * s;
        const float ex = cb.x - kCardPad * s - close_lbl_w - 6.0f * s - esc_w;
        keycap(dl, "Esc", ImVec2(ex, chip_y), s);
        k::PaintText(dl, k::Role::Small, "Close", ImVec2(ex + esc_w + 6.0f * s, chip_y + 2.0f * s),
                     16, t::U32(t::text_dim));
    }

    ImGui::End();
}

// ---- Live FX filter (B-11) -------------------------------------------------------------------
// The effect list the replay server (or the placed Stage FX cues) publishes in
// DLYFXF01: search, Hide all, the category tabs and one row per system with its
// emitting dot, friendly name, owner and file, instance count, Solo and mute.
// Rows name their system by resource id, so a list that reorders between frames
// never mutes the wrong effect.
namespace {
constexpr float kFxRowH = 40.0f, kFxRows = 6.0f, kFxWellPad = 4.0f;

const char* fx_file_name(const char* path) {
    const char* slash = std::strrchr(path, '/');
    return slash ? slash + 1 : path;
}

bool fx_row_matches(const fx_filter::Item& item, int category, const char* query) {
    if (category == 4 && !item.hidden())
        return false;
    if (category >= 1 && category <= 3 && item.category != unsigned(category - 1))
        return false;
    return !query[0] || icontains(item.name, query) || icontains(item.owner, query) ||
           icontains(item.path, query);
}
}  // namespace

void OverlayPanel::draw_live_fx_filter(const EditorSnapshot& state, bool locked, bool card) {
    if (!rail_design_)
        return;
    auto& d = *rail_design_;
    const float s = k::Scale();
    const auto snap = editor_fx_filter_snapshot();
    static const fx_filter::Snapshot kEmpty{};
    const fx_filter::Snapshot& fx = snap ? *snap : kEmpty;
    const unsigned count = std::min(fx.count, fx_filter::kMaxItems);
    const auto collab = editor_collab_snapshot();
    const bool view_only = collab && collab->view_only();
    const bool off = !fx.available() || locked || state.playing || view_only;
    const fx_filter::Item* solo = fx.solo_item();

    if (!card) {
        k::SectionTitle("Live FX filter",
                        "The effects that play right now. Hide the ones you do not want in the "
                        "shot, or solo one.");
        k::VGap(15);
    }

    // Search (34 px) + Hide all / Show all (Secondary 74 px, never blue).
    {
        const bool hide_all = fx.hide_all();
        const char* hide_label = hide_all ? "Show all##fx-hide-all" : "Hide all##fx-hide-all";
        const float hide_w = 74.0f;
        k::BeginRow(34, 8);
        const ImRect field = k::Place(k::Avail() - hide_w - 8.0f, 34);
        search_field("##fx-filter-query", fx_filter_query_, int(sizeof(fx_filter_query_)), field,
                     s, "Search effects, heroes...");
        bool pressed = false;
        {
            f::Greyed dim(off);
            pressed = k::Button(hide_label, hide_w, k::Btn::Secondary);
        }
        k::ItemTooltip(hide_all ? "Bring every particle effect back."
                                : "Hide every particle effect in the live view and exports "
                                  "(r_drawparticles 0). Saved with the shot.");
        k::EndRow();
        if (pressed && !off)
            d.send(EditorAction::SetFxHideAll, hide_all ? 0.0 : 1.0);
    }

    // Content-sized category chip strip (All | Abilities | Combat | World | Hidden N)
    // + quiet Reset button with circular reset icon (Kara proto_drawer_fx.png).
    k::VGap(10);
    {
        char hidden_tab[32];
        if (fx.hidden > 0)
            std::snprintf(hidden_tab, sizeof(hidden_tab), "Hidden %u", fx.hidden);
        else
            std::snprintf(hidden_tab, sizeof(hidden_tab), "Hidden");
        const char* tabs[5]{"All", "Abilities", "Combat", "World", hidden_tab};
        const bool any = fx.hide_all() || fx.hidden || fx.solo_active();
        const float reset_w = std::ceil(k::TextWidth("Reset") + 28.0f);
        auto* cdl = ImGui::GetWindowDrawList();
        k::BeginRow(28, 4);
        for (int ti = 0; ti < 5; ++ti) {
            const float cw = std::ceil(k::TextWidth(tabs[ti], k::Role::BodyMedium)) + 14.0f;
            const ImRect cr = k::Place(cw, 26.0f);
            char tid[32];
            std::snprintf(tid, sizeof(tid), "##fx-cat-%d", ti);
            const ImGuiID gid = ImGui::GetID(tid);
            ImGui::ItemAdd(cr, gid);
            bool chov = false, cheld = false;
            const bool cclk = ImGui::ButtonBehavior(cr, gid, &chov, &cheld);
            const bool active = fx_filter_category_ == ti;
            if (active)
                cdl->AddRectFilled(cr.Min, cr.Max, t::U32(t::button_default), 4.0f * s);
            else if (chov)
                cdl->AddRectFilled(cr.Min, cr.Max, t::U32(t::bg_field_soft), 4.0f * s);
            if (chov)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            const float tw = k::TextWidth(tabs[ti], k::Role::BodyMedium) * s;
            k::PaintText(cdl, k::Role::BodyMedium, tabs[ti],
                         ImVec2(cr.Min.x + (cr.GetWidth() - tw) * 0.5f, cr.Min.y + 4.0f * s), 18.0f,
                         t::U32(active || chov ? t::text_primary : t::text_muted));
            if (cclk)
                fx_filter_category_ = ti;
        }
        k::Spring(reset_w);
        bool reset = false;
        {
            const bool rdis = off || !any;
            const ImRect rr = k::Place(reset_w, 26.0f);
            const ImGuiID rid = ImGui::GetID("Reset##fx-reset");
            ImGui::ItemAdd(rr, rid);
            bool rhov = false, rheld = false;
            reset = !rdis && ImGui::ButtonBehavior(rr, rid, &rhov, &rheld);
            if (rhov && !rdis) {
                cdl->AddRectFilled(rr.Min, rr.Max, IM_COL32(28, 28, 31, 255), 4.0f * s);
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            const ImU32 rcol = t::U32(rdis ? t::text_dim : (rhov ? t::text_primary : t::text_muted));
            const float cy = (rr.Min.y + rr.Max.y) * 0.5f;
            const ImVec2 ic(rr.Min.x + 10.0f * s, cy);
            const float sw = std::max(1.05f, 1.2f * s);
            cdl->PathClear();
            cdl->PathArcTo(ic, 4.0f * s, -2.55f, 2.25f, 16);
            cdl->PathStroke(rcol, ImDrawFlags_None, sw);
            const ImVec2 tip(ic.x - 3.3f * s, ic.y - 2.2f * s);
            const ImVec2 head[3]{ImVec2(tip.x - 0.3f * s, tip.y - 2.3f * s), tip,
                                 ImVec2(tip.x + 2.3f * s, tip.y + 0.2f * s)};
            cdl->AddPolyline(head, 3, rcol, ImDrawFlags_None, sw);
            k::PaintText(cdl, k::Role::BodyMedium, "Reset",
                         ImVec2(rr.Min.x + 20.0f * s, cy - 9.0f * s), 18.0f, rcol);
            if (rhov)
                k::ShowTooltip("Show every effect again: clears each mute, the solo and Hide all.");
        }
        k::EndRow();
        if (reset && !off && any)
            d.send(EditorAction::ResetFxFilter, 0.0);
    }

    // Kara 242 px dk-well (#0E0E0E + 1 px #29292D, radius 4), 48 px selectable rows, no status dot.
    k::VGap(10);
    constexpr float kKaraFxWellH = 242.0f;
    constexpr float kKaraFxRowH = 48.0f;
    std::vector<unsigned> rows;
    rows.reserve(count);
    for (unsigned i = 0; i < count; ++i)
        if (fx_row_matches(fx.items[i], fx_filter_category_, fx_filter_query_))
            rows.push_back(i);
    if (!rows.empty()) {
        bool found_sel = false;
        for (unsigned idx : rows)
            if (fx.items[idx].hash == d.fx_selected_hash)
                found_sel = true;
        if (!found_sel)
            d.fx_selected_hash = fx.items[rows[0]].hash;
    }

    const ImRect well = k::Place(0, kKaraFxWellH);
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(well.Min, well.Max, t::U32(t::bg_field), 4.0f * s);
    dl->AddRect(well.Min, well.Max, t::U32(t::border_default), 4.0f * s, 0, std::max(1.0f, s));
    if (!d.measuring)
        fx_filter_well_rect_[card ? 1 : 0] =
            ImVec4(well.Min.x, well.Min.y, well.Max.x, well.Max.y);

    const ImVec2 list_at(well.Min.x + s, well.Min.y + s);
    const ImVec2 list_size(std::max(1.0f, well.GetWidth() - 2.0f * s),
                           std::max(1.0f, well.GetHeight() - 2.0f * s));
    const float list_wanted = float(rows.size()) * kKaraFxRowH * s;
    const bool scrolls = list_wanted > list_size.y + .5f;
    ImGui::SetCursorScreenPos(list_at);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 4.0f * s);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, t::border_default);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, t::text_dim);
    ImGui::BeginChild(card ? "##fx-filter-list-card" : "##fx-filter-list", list_size,
                      ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | (scrolls ? 0 : ImGuiWindowFlags_NoScrollbar));
    auto* rdl = ImGui::GetWindowDrawList();
    if (rows.empty()) {
        // Kara #15: unified boxed (i) notice inside empty Live FX filter list.
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const char* line = !fx.available() ? "No effects to list yet."
                           : count == 0    ? "Nothing is emitting right now."
                                           : "No effect matches.";
        const char* sub = !fx.available()
                              ? (state.stage ? "Place Stage FX cues to filter them here."
                                             : "Load a replay; effects list as they play.")
                          : count == 0 ? "Scrub or play to a moment with effects."
                                       : "Clear the search or pick another tab.";
        const float pad = 10.0f * s;
        const float box_w = std::max(60.0f * s, list_size.x - 2.0f * pad);
        const float box_h = 48.0f * s;
        const ImVec2 b0(at.x + pad, at.y + pad);
        const ImVec2 b1(b0.x + box_w, b0.y + box_h);
        rdl->AddRectFilled(b0, b1, t::U32(t::bg_field_soft), 4.0f * s);
        rdl->AddRect(ImVec2(b0.x + 0.5f * s, b0.y + 0.5f * s),
                     ImVec2(b1.x - 0.5f * s, b1.y - 0.5f * s), t::U32(t::border_default),
                     3.5f * s, 0, s);
        k::StaticInfoIcon(rdl, ImVec2(b0.x + 10.0f * s, b0.y + 9.5f * s),
                          t::U32(t::text_muted));
        k::PaintText(rdl, k::Role::Body, line, ImVec2(b0.x + 31.0f * s, b0.y + 8.0f * s), 16,
                     t::U32(t::text_muted));
        k::PaintText(rdl, k::Role::Small, sub, ImVec2(b0.x + 31.0f * s, b0.y + 25.0f * s), 15,
                     t::U32(t::text_dim));
    }
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float row_w = list_size.x - (scrolls ? 6.0f * s : 0.0f);
    for (std::size_t at = 0; at < rows.size(); ++at) {
        const unsigned index = rows[at];
        const fx_filter::Item& item = fx.items[index];
        ImGui::PushID(int(index));
        const ImVec2 p0(origin.x, origin.y + float(at) * kKaraFxRowH * s);
        const ImVec2 p1(p0.x + row_w, p0.y + kKaraFxRowH * s);
        const float cy = (p0.y + p1.y) * .5f;
        const bool is_sel = (item.hash == d.fx_selected_hash);
        const bool shown = !fx.hide_all() && (solo ? solo == &item : !item.hidden());

        // Right-side hit geometry: eye (24 px), Solo pill (hover/selected/solo, never when hidden), count.
        const float eye_x = p1.x - 32.0f * s;
        const float solo_w = badge_width("Solo") * s;
        const float solo_x = eye_x - 8.0f * s - solo_w;

        const bool row_mouse_over = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                                    ImGui::IsMouseHoveringRect(p0, p1);

        // Background + bottom 1 px hairline FIRST so instance count xN paints ON TOP!
        if (is_sel)
            rdl->AddRectFilled(p0, p1, t::U32(t::list_selected));
        else if (row_mouse_over)
            rdl->AddRectFilled(p0, p1, t::U32(t::list_hover));
        if (at + 1 < rows.size())
            rdl->AddLine(ImVec2(p0.x, p1.y - s), ImVec2(p1.x, p1.y - s), t::U32(t::border_default), s);

        // Whole-row hover detection for showing Solo pill & #17171A hover / #1F2027 selected fill.
        const bool show_solo = !item.hidden() && (row_mouse_over || is_sel || item.solo());
        float right = (show_solo ? solo_x : eye_x) - 8.0f * s;
        char instances[16]{};
        if (!item.hidden() && item.instances > 1) {
            std::snprintf(instances, sizeof(instances), "x%u", unsigned(item.instances));
            const float w = std::ceil(k::TextWidth(instances, k::Role::Small)) * s;
            right -= w;
            k::PaintText(rdl, k::Role::Small, instances, ImVec2(right, cy - 8.0f * s), 16,
                         t::U32(shown ? t::text_dim : t::icon_disabled));
            right -= 8.0f * s;
        }

        const Press row = press("##fx-row", p0, ImVec2(std::max(1.0f, right - p0.x), p1.y - p0.y));
        if (row.clicked && !d.measuring)
            d.fx_selected_hash = item.hash;
        if (row.hovered)
            k::ShowTooltip(item.path);

        // 8 px left pad, two lines (name + owner · file), NO status dot.
        const float x = p0.x + 8.0f * s;
        const float text_w = std::max(20.0f, (right - x) / s);
        const ImVec4 name_col = !shown ? t::icon_disabled
                                       : (is_sel || row_mouse_over ? t::text_primary : t::text_muted);
        const ImVec4 sub_col = !shown ? t::icon_disabled : t::text_dim;
        k::PaintText(rdl, k::Role::BodyMedium,
                     fit_text(item.name, text_w, k::Role::BodyMedium).c_str(),
                     ImVec2(x, p0.y + 7.0f * s), 18, t::U32(name_col));
        char sub[96];
        std::snprintf(sub, sizeof(sub), "%s \xC2\xB7 %s", item.owner, fx_file_name(item.path));
        k::PaintText(rdl, k::Role::Small, fit_text(sub, text_w, k::Role::Small).c_str(),
                     ImVec2(x, p0.y + 25.0f * s), 16, t::U32(sub_col));

        // Solo pill (neutral grey #29292D when active, #17171A at rest — never blue).
        ImGui::BeginDisabled(off);
        Press solo_hit{};
        if (show_solo) {
            solo_hit = press("##fx-solo", ImVec2(solo_x, cy - 10.0f * s), ImVec2(solo_w, 20.0f * s));
            badge(rdl, "Solo", ImVec2(solo_x, cy - 10.0f * s), s,
                  item.solo()        ? t::U32(t::button_default)
                  : solo_hit.hovered ? t::U32(t::button_hover)
                                     : t::U32(t::bg_field_soft),
                  t::U32(item.solo() || solo_hit.hovered ? t::text_primary : t::text_muted), 20.0f);
            if (solo_hit.hovered)
                k::ShowTooltip(item.solo() ? "Stop the solo; every effect shows again."
                                           : "Show only this effect while you look and export. "
                                             "Never saved with the shot.");
        }
        const bool eye = icon_button("##fx-eye", item.hidden() ? Ico::EyeOff : Ico::Eye,
                                     ImVec2(eye_x, cy - 12.0f * s), s,
                                     item.hidden() ? "Show this effect."
                                                   : "Mute this effect in the live view "
                                                     "and exports.",
                                     24.0f, false, 15.0f);
        ImGui::EndDisabled();
        if (!off) {
            const std::uint32_t lo = std::uint32_t(item.hash);
            const std::uint32_t hi = std::uint32_t(item.hash >> 32);
            if (solo_hit.clicked) {
                if (item.solo()) {
                    d.send(EditorAction::SetFxSolo, 0.0);
                } else {
                    CameraPose pose{};
                    pose[0] = double(lo);
                    pose[1] = double(hi);
                    d.send(EditorAction::SetFxSolo, 1.0, &pose);
                }
            } else if (eye) {
                CameraPose pose{};
                pose[0] = item.hidden() ? 0.0 : 1.0;
                pose[1] = double(lo);
                pose[2] = double(hi);
                d.send(EditorAction::SetFxHidden, double(index), &pose);
            }
        }
        ImGui::PopID();
    }
    if (!rows.empty()) {
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(ImVec2(1.0f, list_wanted));
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();

    k::VGap(10);
    k::Text(view_only ? "Viewers browse the list; the host sets the filter."
                      : "Applies to live view and exports. Saved with shot.",
            t::text_dim, k::Role::Small, 16);
}

// The Stage pop-out: the same widget on a calm glass card under the tool strip.
void OverlayPanel::draw_studio_fx_filter(const EditorSnapshot& state) {
    if (!rail_design_)
        return;
    auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x;
    const float dh = io.DisplaySize.y;

    constexpr float kHead = 48.0f, kCardPad = 20.0f, kCardW = 520.0f;
    const float card_w = std::round(std::min(kCardW * s, dw - 32.0f * s));
    const float card_h = std::round((kHead + 16.0f + studio_fx_filter_body_ + 18.0f) * s);
    const ImVec2 ca(std::round((dw - card_w) * .5f),
                    std::round(std::max(16.0f * s, std::min(118.0f * s, (dh - card_h) * .3f))));
    const ImVec2 cb(ca.x + card_w, ca.y + card_h);

    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar;
    // The card is not modal: the stage stays visible and live around it, so a
    // mute is seen the moment it lands.
    ImGui::SetNextWindowPos(ca);
    ImGui::SetNextWindowSize(ImVec2(card_w, card_h));
    ImGui::Begin("##studio-fx-filter", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    auto* dl = ImGui::GetWindowDrawList();
    k::DropShadow(dl, ImRect(ca, cb), 10.0f, ImVec4(0, 0, 0, .55f), 44.0f, 16.0f);
    glass(dl, rail_background_, ca, cb, s, 10.0f);
    studio_rects_[5] = ImVec4(ca.x, ca.y, cb.x, cb.y);
    rail_drawer_rects_[2] = studio_rects_[5];

    // Header: title, live count, shortcut chip, Esc + Close.
    const float head_cy = ca.y + kHead * .5f * s;
    k::PaintText(dl, k::Role::Title, "FX filter",
                 ImVec2(ca.x + kCardPad * s, head_cy - 9.0f * s), 18, t::U32(t::text_primary));
    float hx = ca.x + (kCardPad + std::ceil(k::TextWidth("FX filter", k::Role::Title)) + 10.0f) * s;
    char key_text[32]{};
    scene_key_text(SceneKey::FxFilter, key_text, sizeof(key_text));
    if (key_text[0]) {
        keycap(dl, key_text, ImVec2(hx, head_cy - 10.0f * s), s);
        hx += (keycap_width(key_text) + 10.0f) * s;
    }
    if (const auto fx = editor_fx_filter_snapshot(); fx && fx->available()) {
        char detail[48];
        if (fx->hidden)
            std::snprintf(detail, sizeof(detail), "%u live \xC2\xB7 %u hidden", fx->live,
                          fx->hidden);
        else
            std::snprintf(detail, sizeof(detail), "%u live", fx->live);
        k::PaintText(dl, k::Role::Small, detail, ImVec2(hx, head_cy - 8.0f * s), 16,
                     t::U32(t::text_dim));
    }
    const float close_x = cb.x - 14.0f * s - 26.0f * s;
    const float esc_w = keycap_width("Esc") * s;
    keycap(dl, "Esc", ImVec2(close_x - 8.0f * s - esc_w, head_cy - 10.0f * s), s);
    if (icon_button("##studio-fx-filter-close", Ico::Close, ImVec2(close_x, head_cy - 13.0f * s),
                    s, "Close the FX filter (Esc).")) {
        studio_fx_filter_open_ = false;
        ImGui::End();
        return;
    }
    hairline(dl, ca.x + s, cb.x - s, ca.y + kHead * s, s);

    const auto rec = editor_recording_status();
    const bool locked = editor_recording_locks_cameras(rec.state);
    k::BeginRegion(ImVec2(ca.x + kCardPad * s, ca.y + (kHead + 16.0f) * s),
                   card_w / s - 2.0f * kCardPad);
    draw_live_fx_filter(state, locked, true);
    const float used = k::EndRegion();
    if (std::abs(used - studio_fx_filter_body_) > .5f)
        studio_fx_filter_body_ = used;
    ImGui::End();
}

namespace {
constexpr const char kViewportSettingsFile[] = "viewport_settings.txt";
constexpr const char kViewportSettingsHeader[] = "DLYVIEWPORT 1";
}  // namespace

void viewport_settings_load(SandboxUiState& sandbox, const std::string& dir) {
    if (dir.empty() || sandbox.viewport_settings_dir == dir)
        return;
    sandbox.viewport_settings_dir = dir;
    try {
        std::ifstream file(std::filesystem::u8path(dir) / kViewportSettingsFile, std::ios::binary);
        std::string line;
        if (!file || !std::getline(file, line))
            return;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line != kViewportSettingsHeader)
            return;
        while (std::getline(file, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const std::size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string key = line.substr(0, eq);
            const std::string val = line.substr(eq + 1);
            char* end = nullptr;
            if (key == "gizmo_scale") {
                const float v = std::strtof(val.c_str(), &end);
                if (end && end != val.c_str() && std::isfinite(v))
                    sandbox.gizmo_scale = std::clamp(v, 0.5f, 2.0f);
            } else if (key == "bone_dot_scale") {
                const float v = std::strtof(val.c_str(), &end);
                if (end && end != val.c_str() && std::isfinite(v))
                    sandbox.bone_dot_scale = std::clamp(v, 0.5f, 2.0f);
            } else if (key == "gizmo_constant_screen") {
                sandbox.gizmo_constant_screen = (val == "1" || val == "true");
            } else if (key == "rig_shape_controls") {
                sandbox.rig_shape_controls = (val == "1" || val == "true");
            }
        }
    } catch (...) {
    }
}

void viewport_settings_save(const SandboxUiState& sandbox) {
    const std::string& dir = !sandbox.viewport_settings_dir.empty()
                                 ? sandbox.viewport_settings_dir
                                 : sandbox.catalog_cache.cache_dir();
    if (dir.empty())
        return;
    try {
        const auto folder = std::filesystem::u8path(dir);
        std::error_code dir_ec;
        std::filesystem::create_directories(folder, dir_ec);
        const auto target = folder / kViewportSettingsFile;
        auto temp = target;
        temp += ".tmp";
        {
            std::ofstream file(temp, std::ios::binary | std::ios::trunc);
            if (!file)
                return;
            char buf[128];
            std::snprintf(buf, sizeof(buf),
                          "%s\ngizmo_scale=%.3f\nbone_dot_scale=%.3f\n"
                          "gizmo_constant_screen=%d\nrig_shape_controls=%d\n",
                          kViewportSettingsHeader,
                          double(std::clamp(sandbox.gizmo_scale, 0.5f, 2.0f)),
                          double(std::clamp(sandbox.bone_dot_scale, 0.5f, 2.0f)),
                          sandbox.gizmo_constant_screen ? 1 : 0,
                          sandbox.rig_shape_controls ? 1 : 0);
            file << buf;
            file.flush();
            if (!file)
                return;
        }
        std::error_code ec;
        std::filesystem::rename(temp, target, ec);
        if (ec) {
            std::error_code rm_ec;
            std::filesystem::remove(target, rm_ec);
            ec.clear();
            std::filesystem::rename(temp, target, ec);
            if (ec)
                std::filesystem::remove(temp, rm_ec);
        }
    } catch (...) {
    }
}

void OverlayPanel::draw_replay_lift_modal(const EditorSnapshot& state) {
    if (state.replay_lift_state == kEditorLiftIdle || !rail_design_)
        return;
    auto& d = *rail_design_;
    const auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x, dh = io.DisplaySize.y;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBackground;

    // Dimmed stage backdrop matching Quick Search & Settings modals.
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(dw, dh));
    ImGui::Begin("##replay-lift-backdrop", nullptr, flags | ImGuiWindowFlags_NoFocusOnAppearing);
    auto* bdl = ImGui::GetWindowDrawList();
    bdl->AddRectFilled(ImVec2(0, 0), ImVec2(dw, dh), ImGui::GetColorU32(ImVec4(0.03f, 0.04f, 0.06f, 0.56f)));
    ImGui::End();

    const bool loading = state.replay_lift_state == kEditorLiftSampling ||
                         state.replay_lift_state == kEditorLiftOpeningStage;
    const bool ready = state.replay_lift_state == kEditorLiftReady;
    const bool is_err = state.replay_lift_state == kEditorLiftError;

    constexpr float kCardW = 420.0f;
    constexpr float kPad = 20.0f;
    const float body_h = loading ? 116.0f : (ready ? 136.0f : 124.0f);
    const float card_w = std::round(kCardW * s);
    const float card_h = std::round(body_h * s);
    const ImVec2 ca(std::round((dw - card_w) * 0.5f), std::round((dh - card_h) * 0.44f));
    const ImVec2 cb(ca.x + card_w, ca.y + card_h);

    ImGui::SetNextWindowPos(ca);
    ImGui::SetNextWindowSize(ImVec2(card_w, card_h));
    ImGui::Begin("##replay-lift-modal", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    auto* dl = ImGui::GetWindowDrawList();
    glass(dl, rail_background_, ca, cb, s, 12.0f);

    const char* heading =
        state.replay_lift_state == kEditorLiftSampling       ? "Lifting replay span to Stage"
        : state.replay_lift_state == kEditorLiftOpeningStage ? "Opening in Stage"
        : ready                                              ? "Stage shot ready"
                                                             : "Lift to Stage failed";
    const char* badge_txt =
        state.replay_lift_state == kEditorLiftSampling       ? "Sampling"
        : state.replay_lift_state == kEditorLiftOpeningStage ? "Loading"
        : ready                                              ? "Saved"
                                                             : "Error";
    const char* detail =
        state.message[0]
            ? state.message
            : (state.replay_lift_state == kEditorLiftSampling
                   ? "Sampling animated heroes, nearby map entities, and camera motion..."
               : state.replay_lift_state == kEditorLiftOpeningStage
                   ? "Loading Midtown and spawning lifted heroes & map entities onto Stage..."
               : ready ? "Saved to DeadlockDolly/Shots/Stage. Open directly in Stage mode?"
                       : "Unable to complete Replay-to-Stage capture.");

    const float content_w = kCardW - 2.0f * kPad;
    k::BeginRegion(ImVec2(ca.x + kPad * s, ca.y + 18.0f * s), content_w);
    k::BeginRow(20, 8);
    k::Text(heading, t::text_primary, k::Role::Title, 20);
    const float bw = std::ceil(k::TextWidth(badge_txt, k::Role::Small));
    k::Spring(bw);
    k::Text(badge_txt,
            is_err ? t::status_error : (ready ? t::accent_hover : t::text_dim),
            k::Role::Small, 20, bw, k::Align::Right);
    k::EndRow();
    k::VGap(10);
    k::Text(fit_text(detail, content_w, k::Role::Body).c_str(), t::text_muted, k::Role::Body, 18,
            content_w);
    if (loading) {
        k::VGap(18);
        const ImVec2 bar_a(ca.x + kPad * s, ca.y + (body_h - 24.0f) * s);
        const ImVec2 bar_b(cb.x - kPad * s, bar_a.y + 5.0f * s);
        dl->AddRectFilled(bar_a, bar_b, t::U32(t::bg_field), 3.0f * s);
        const float span = bar_b.x - bar_a.x;
        const float seg_w = span * 0.34f;
        const float t_phase = std::fmod(float(ImGui::GetTime()) * 0.75f, 1.0f);
        const float sx = bar_a.x + (span - seg_w) * (0.5f - 0.5f * std::cos(t_phase * 6.2831853f));
        dl->AddRectFilled(ImVec2(sx, bar_a.y), ImVec2(sx + seg_w, bar_b.y),
                          t::U32(t::accent_default), 3.0f * s);
    } else if (ready) {
        k::VGap(18);
        k::BeginRow(32, 8);
        const float stay_w = 132.0f;
        if (k::Button("Stay in Replay##lift-modal-stay", stay_w, k::Btn::Secondary))
            d.send(EditorAction::ReplayLiftToStage, double(kReplayLiftOpDismiss));
        if (k::Button("Open in Stage##lift-modal-open", 0.0f, k::Btn::Primary))
            d.send(EditorAction::ReplayLiftToStage, double(kReplayLiftOpOpenInStage));
        k::EndRow();
    } else {
        k::VGap(18);
        k::BeginRow(32, 8);
        k::Spring(110.0f);
        if (k::Button("Dismiss##lift-modal-dismiss", 110.0f, k::Btn::Secondary))
            d.send(EditorAction::ReplayLiftToStage, double(kReplayLiftOpDismiss));
        k::EndRow();
    }
    k::EndRegion();
    if (!loading && ImGui::IsKeyPressed(ImGuiKey_Escape))
        d.send(EditorAction::ReplayLiftToStage, double(kReplayLiftOpDismiss));
    ImGui::End();
}

void OverlayPanel::draw_stage_bone_picker_popover(const EditorSnapshot& state) {
    if (!rail_design_ || !state.stage)
        return;
    auto& d = *rail_design_;
    auto& sandbox = d.sandbox;
    auto& bp = sandbox.bone_picker;
    if (!bp.open())
        return;

    const auto info = sr::rig_info(bp.target_uid);
    if (!info || info->names.empty()) {
        bp.close();
        return;
    }

    auto commit_bone = [&](std::uint32_t key, const char* bname) {
        if (bp.mode == SandboxUiState::BonePickerMode::RigPose) {
            sandbox.rig_bone_key = key;
            sandbox.rig_region = int(rig::Region::Count); // All so picked bone stays visible
            sandbox.pose_section = 4;
        } else if (bp.mode == SandboxUiState::BonePickerMode::ConstraintAnchor) {
            sandbox.constraint_bone_key = key;
            std::snprintf(sandbox.constraint_bone_name, sizeof(sandbox.constraint_bone_name), "%s",
                          bname ? bname : "");
        } else if (bp.mode == SandboxUiState::BonePickerMode::StageBoneCamera) {
            sandbox.stage_bone_cam_point = 2;
            sandbox.stage_cam_bone_uid = bp.target_uid;
            sandbox.stage_cam_bone_key = key;
            std::snprintf(sandbox.stage_cam_bone_name, sizeof(sandbox.stage_cam_bone_name), "%s",
                          bname ? bname : "");
        }
        bp.close();
    };

    // If the user clicked a 3D bone dot directly on the hero, commit immediately.
    if (bp.viewport_picked_key != 0) {
        commit_bone(bp.viewport_picked_key, bp.viewport_picked_name);
        return;
    }

    const auto& io = ImGui::GetIO();
    const float s = panel_scale;
    const float font_scale = s / rail_font_dpi_;
    const float dw = io.DisplaySize.x, dh = io.DisplaySize.y;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBackground;

    // Resolve hero name from current scene snapshot.
    const char* hero_name = "Hero";
    if (const auto scene_ptr = editor_scene_sandbox_snapshot()) {
        const unsigned count = std::min<unsigned>(scene_ptr->count, unsigned(ss::kMaxItems));
        for (unsigned i = 0; i < count; ++i) {
            if (scene_ptr->items[i].uid == bp.target_uid) {
                hero_name = item_display_name(scene_ptr->items[i]);
                break;
            }
        }
    }
    const char* mode_label =
        bp.mode == SandboxUiState::BonePickerMode::RigPose            ? "Pose"
        : bp.mode == SandboxUiState::BonePickerMode::ConstraintAnchor ? "Constraint"
        : bp.mode == SandboxUiState::BonePickerMode::StageBoneCamera  ? "Bone camera"
                                                                      : "Attach";

    // Filter joints by search, Common/All, and region.
    static constexpr const char* kRegionLabels[5] = {"All", "Head", "Torso", "Arms", "Legs"};
    const std::size_t known = std::min(info->names.size(), info->classes.size());
    std::vector<std::size_t> matches;
    matches.reserve(known);
    for (std::size_t b = 0; b < known; ++b) {
        const auto& cls = info->classes[b];
        if (bp.common_only && cls.helper)
            continue;
        if (bp.region >= 0) {
            const rig::Region r = cls.region;
            const bool reg_ok =
                (bp.region == 0 && r == rig::Region::Head) ||
                (bp.region == 1 && r == rig::Region::Torso) ||
                (bp.region == 2 && (r == rig::Region::LeftArm || r == rig::Region::RightArm)) ||
                (bp.region == 3 && (r == rig::Region::LeftLeg || r == rig::Region::RightLeg));
            if (!reg_ok)
                continue;
        }
        if (bp.search[0] && !icontains(info->names[b].c_str(), bp.search))
            continue;
        matches.push_back(b);
    }

    constexpr float kPopW = 316.0f;
    constexpr float kPad = 14.0f;
    constexpr float kListRowH = 26.0f;
    const float list_h = std::clamp(float(std::max<std::size_t>(matches.size(), 1)) * kListRowH + 6.0f,
                                    72.0f, 224.0f);
    const float pop_h = 44.0f + 10.0f + 30.0f + 8.0f + 26.0f + 6.0f + 24.0f + 10.0f + list_h + kPad;
    const float w_px = std::round(kPopW * s);
    const float h_px = std::round(std::min(pop_h * s, dh - 140.0f * s));

    // Anchor cleanly beside the Right Inspector card (to its left), or beside
    // the upward Camera drawer when launched from StageBoneCamera.
    float px = dw - w_px - 18.0f * s;
    float py = 12.0f * s;
    if (bp.mode == SandboxUiState::BonePickerMode::StageBoneCamera &&
        studio_rects_[4].z > studio_rects_[4].x) {
        px = studio_rects_[4].z + 8.0f * s;
        if (px + w_px > dw - 10.0f * s)
            px = studio_rects_[4].x - w_px - 8.0f * s;
        py = studio_rects_[4].y;
    } else if (studio_rects_[2].z > studio_rects_[2].x) {
        px = studio_rects_[2].x - w_px - 8.0f * s;
        py = bp.anchor_screen.y > 0.0f ? (bp.anchor_screen.y - 44.0f * s) : studio_rects_[2].y;
    } else if (bp.anchor_screen.x > 0.0f) {
        px = bp.anchor_screen.x + 12.0f * s;
        py = bp.anchor_screen.y;
    }
    const float max_bottom = (studio_rects_[3].w > studio_rects_[3].y)
                                 ? (studio_rects_[3].y - 8.0f * s)
                                 : (dh - 80.0f * s);
    px = std::round(std::clamp(px, 10.0f * s, std::max(10.0f * s, dw - w_px - 10.0f * s)));
    py = std::round(std::clamp(py, 10.0f * s, std::max(10.0f * s, max_bottom - h_px)));

    ImGui::SetNextWindowPos(ImVec2(px, py));
    ImGui::SetNextWindowSize(ImVec2(w_px, h_px));
    ImGui::Begin("##stage-bone-picker", nullptr, flags);
    ImGui::SetWindowFontScale(font_scale);
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetWindowPos();
    const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
    glass(dl, rail_background_, a, b, s, 10.0f);

    // Header: "Pick bone" + hero/mode badge + close.
    const float head_cy = a.y + 22.0f * s;
    k::PaintText(dl, k::Role::Title, "Pick bone", ImVec2(a.x + kPad * s, head_cy - 9.0f * s), 18,
                 t::U32(t::text_primary));
    char tag_buf[64];
    std::snprintf(tag_buf, sizeof(tag_buf), "%s \xC2\xB7 %s", hero_name, mode_label);
    const float title_w = std::ceil(k::TextWidth("Pick bone", k::Role::Title)) * s;
    const float close_x = b.x - kPad * s - 24.0f * s;
    const float tag_x = a.x + kPad * s + title_w + 8.0f * s;
    const float tag_room = std::max(40.0f, (close_x - 6.0f * s - tag_x) / s);
    k::PaintText(dl, k::Role::Small, fit_text(tag_buf, tag_room, k::Role::Small).c_str(),
                 ImVec2(tag_x, head_cy - 7.0f * s), 16, t::U32(t::text_muted));
    if (icon_button("##stage-bp-close", Ico::Close, ImVec2(close_x, head_cy - 12.0f * s), s,
                    "Close Stage Bone Picker (Esc).", 24.0f, false, 14.0f)) {
        bp.close();
        ImGui::End();
        return;
    }
    hairline(dl, a.x + s, b.x - s, a.y + 44.0f * s, s);

    // Search + Common/All + Region tabs.
    const float inner_w = kPopW - 2.0f * kPad;
    float y = a.y + 54.0f * s;
    search_field("##stage-bp-search", bp.search, int(sizeof(bp.search)),
                 ImRect(ImVec2(a.x + kPad * s, y), ImVec2(b.x - kPad * s, y + 30.0f * s)), s,
                 "Search joints or click a bone in 3D");
    y += 38.0f * s;

    k::BeginRegion(ImVec2(a.x + kPad * s, y), inner_w);
    {
        const float half = std::floor((inner_w - 4.0f) * 0.5f);
        k::BeginRow(26, 4);
        if (k::Tab("Common##stage-bp-common", bp.common_only, half))
            bp.common_only = true;
        if (k::Tab("All joints##stage-bp-all", !bp.common_only, 0.0f))
            bp.common_only = false;
        k::EndRow();
    }
    k::VGap(6);
    {
        const float rw = std::floor((inner_w - 16.0f) / 5.0f);
        k::BeginRow(24, 4);
        for (int ri = 0; ri < 5; ++ri) {
            char rid[36];
            std::snprintf(rid, sizeof(rid), "%s##stage-bp-reg-%d", kRegionLabels[ri], ri);
            if (k::Tab(rid, bp.region == (ri - 1), ri == 4 ? 0.0f : rw))
                bp.region = ri - 1;
        }
        k::EndRow();
    }
    k::EndRegion();
    y += (26.0f + 6.0f + 24.0f + 10.0f) * s;

    // Scrollable joint list synced with live 3D bone halo ring.
    const float child_h = std::max(48.0f * s, b.y - kPad * s - y);
    ImGui::SetCursorScreenPos(ImVec2(a.x + kPad * s, y));
    ImGui::BeginChild("##stage-bp-list", ImVec2(inner_w * s, child_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground);
    ImGui::SetWindowFontScale(font_scale);
    bp.hovered_key = 0;
    const std::uint32_t active_key =
        bp.mode == SandboxUiState::BonePickerMode::RigPose            ? sandbox.rig_bone_key
        : bp.mode == SandboxUiState::BonePickerMode::ConstraintAnchor ? sandbox.constraint_bone_key
        : bp.mode == SandboxUiState::BonePickerMode::StageBoneCamera  ? sandbox.stage_cam_bone_key
                                                                      : 0u;
    if (matches.empty()) {
        k::PaintText(ImGui::GetWindowDrawList(), k::Role::Small, "No matching joints.",
                     ImGui::GetCursorScreenPos(), 16, t::U32(t::text_dim));
    } else {
        auto* ldl = ImGui::GetWindowDrawList();
        const float lw = ImGui::GetContentRegionAvail().x;
        for (std::size_t idx : matches) {
            const char* bname = info->names[idx].c_str();
            const std::uint32_t bkey = rig::bone_key(bname);
            const rig::Region r = info->classes[idx].region;
            const char* rtag = r == rig::Region::Head     ? "Head"
                             : r == rig::Region::Torso    ? "Torso"
                             : (r == rig::Region::LeftArm || r == rig::Region::RightArm) ? "Arm"
                             : (r == rig::Region::LeftLeg || r == rig::Region::RightLeg) ? "Leg"
                                                                                         : "Other";
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const ImVec2 p1(p0.x + lw, p0.y + kListRowH * s);
            char row_id[80];
            std::snprintf(row_id, sizeof(row_id), "##stage-bp-row-%u", bkey);
            const Press pr = press(row_id, p0, ImVec2(lw, kListRowH * s));
            const bool is_sel = bkey == active_key;
            if (is_sel) {
                ldl->AddRectFilled(p0, p1, t::U32(t::list_selected), 4.0f * s);
                ldl->AddRect(p0, p1, t::U32(t::border_chip), 4.0f * s, 0, s);
            } else if (pr.hovered) {
                ldl->AddRectFilled(p0, p1, t::U32(t::list_hover), 4.0f * s);
            }
            if (pr.hovered)
                bp.hovered_key = bkey;
            const float rtag_w = std::ceil(k::TextWidth(rtag, k::Role::Small)) * s;
            const float name_room = std::max(40.0f, (lw - rtag_w - 22.0f * s) / s);
            k::PaintText(ldl, k::Role::BodyMedium,
                         fit_text(bname, name_room, k::Role::BodyMedium).c_str(),
                         ImVec2(p0.x + 8.0f * s, p0.y + 4.0f * s), 18,
                         t::U32(is_sel || pr.hovered ? t::text_primary : t::text_muted));
            k::PaintText(ldl, k::Role::Small, rtag,
                         ImVec2(p1.x - rtag_w - 8.0f * s, p0.y + 5.0f * s), 16,
                         t::U32(t::text_dim));
            ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y + 1.0f * s));
            if (pr.clicked) {
                commit_bone(bkey, bname);
                break;
            }
        }
    }
    ImGui::EndChild();

    if (ImGui::IsKeyPressed(ImGuiKey_Escape))
        bp.close();
    ImGui::End();
}

}  // namespace dolly
