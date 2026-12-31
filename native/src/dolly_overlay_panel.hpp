// ImGui presentation only. Called with the overlay context current and its render lock held.
#pragma once
#include "dolly_editor.hpp"
#include "dolly_edit_order.hpp"
#include "dolly_bone_picker.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_visualization.hpp"
#include "dolly_retry_backoff.hpp"
#include "dolly_camera_pip.hpp"
#include "dolly_camera_pip_runtime.hpp"
#include "imgui.h"
#include <memory>
#include <set>
#include <string>
#include <vector>
struct ImGuiSettingsHandler;

namespace dolly {
struct RailDesignState;
struct EditorReplayEvents;
struct ReplayLoopFrame {
    ImVec2 origin{};
    float s = 1;
    float track_x0 = 0, track_x1 = 0;
    double view_start = 0, view_end = 1;
    float range_min = 0, full_range = 1;
    bool shot = false;
    double start_tick = 0, tick_rate = 64;
    bool have_rate = false;
    std::int64_t min_tick = 0, max_tick = 1, cursor_tick = 0;
    const EditorReplayEvents* events = nullptr;
    int player_filter = -1;
    bool editable = false;
};
bool key_cap_label(std::uint16_t vk, std::uint32_t modifiers, char* out,
                   std::size_t capacity) noexcept;
enum class CaptureHint { EmptyLane, LockEmpty, CameraPill };
void anim_capture_hint(CaptureHint kind, const char* camera, std::uint16_t vk,
                       std::uint32_t modifiers, char* out, std::size_t capacity) noexcept;
// Rail layout scale against the 1920x1080 design, clamped so tiny displays
// still lay out (the rail and both pickers share it).
float rail_layout_scale(ImVec2 display, float dpi = 0.0f) noexcept;
double gizmo_axis_world_length(const VisualizationView& view, const double origin[3], float scale);
struct PickerPortrait {
    void (*reset)() noexcept;
    void (*update)(const PickerFrame&) noexcept;
    ImTextureID (*texture)() noexcept;
};

constexpr bool overlay_draws_cursor(bool panel, bool sandbox_drawn,
                                    bool viewport_fly_hides_cursor) noexcept {
    return panel && !(sandbox_drawn && viewport_fly_hides_cursor);
}

class OverlayPanel {
public:
    bool lite_mode() const noexcept { return lite_mode_; }
    void style_panel();
    void initialize_layout();
    // Commit completed layout gestures after Render, never through ImGui's
    // truncate-in-place file writer. force also flushes pending shutdown state.
    bool flush_layout(bool force = false) noexcept;
    void load_panel_fonts(float scale);
    void set_display_dpi_scale(float dpi) noexcept { rail_display_dpi_ = dpi; }
    void reset_fonts() noexcept {
        panel_font = heading_font = title_font = rail_font_ = rail_heading_ = nullptr;
        rail_medium_ = rail_small_ = rail_chip_ = rail_label_ = nullptr;
        rail_loading_title_ = nullptr;
        panel_scale = 1.0f;
    }
    bool guides_visible(const EditorSnapshot& state, bool desktop_preview = false) noexcept;
    bool preview_guides_visible(const EditorSnapshot&, const VisualizationPreview&) noexcept;
    bool framing_grid_visible(const EditorSnapshot& state) noexcept;
    void draw_path_guides(const EditorSnapshot& state,
                          const std::shared_ptr<const VisualizationPath>& path, bool desktop_preview = false);
    void draw_framing_grid(const EditorSnapshot& state);
    bool blocking_visible(const EditorSnapshot& state) noexcept;
    void draw_blocking_overlays(const EditorSnapshot& state);
    bool shader_notice_visible(const EditorSnapshot& state) const noexcept;
    void draw_shader_notice(bool stage = false);
    bool hero_take_notice_visible(const EditorSnapshot& state) const noexcept;
    void draw_hero_take_notice(const EditorSnapshot& state);
    bool capture_replace_prompt_visible(const EditorSnapshot& state) const noexcept;
    void draw_capture_replace_prompt(const EditorSnapshot& state);
    ImVec4 capture_prompt_rect() const noexcept { return capture_prompt_rect_; }
    void set_shader_notice_art(ImTextureID icon, ImTextureID chalk) noexcept {
        shader_notice_icon_ = icon;
        shader_notice_chalk_ = chalk;
    }
    void reset_shader_notice_clock() noexcept { shader_notice_start_ = -1.0; }
    void reset_hero_take_notice_clock() noexcept { hero_take_notice_start_ = -1.0; }
    bool native_killfeed_visible(const EditorSnapshot& state) const noexcept;
    void draw_native_killfeed(const EditorSnapshot& state, ImDrawList* target_dl = nullptr);
    void set_test_killfeed_preview(bool on) noexcept;
    void set_test_viewport_pick(bool on) noexcept;
    void set_test_section_hover(int section_idx) noexcept;
    void kara_section_float(int section_idx, float x, float y, int mode = -1);
    void kara_section_dock(int section_idx, unsigned tab, int col, int order, int mode = -1);
    void kara_section_set_collapsed(int section_idx, bool collapsed, int mode = -1);
    void kara_section_expand_all(int mode = -1);
    void kara_section_reset(int mode = -1);
    void set_cam_tab(int tab) noexcept;
    void set_follow_tab(int tab) noexcept;
    void set_weather_tab(int tab) noexcept;
    int kara_drawer_cols(unsigned tab, int mode = -1) const noexcept;
    bool kara_section_is_floating(int section_idx, int mode = -1) const noexcept;
    bool kara_section_is_collapsed(int section_idx, int mode = -1) const noexcept;
    ImVec4 kara_section_slot_rect(int section_idx, int mode = -1) const noexcept;
    int kara_section_tab(int section_idx, int mode = -1) const noexcept;
    int kara_section_col(int section_idx, int mode = -1) const noexcept;
    void cancel_position_graph() noexcept;
    void clear_fx_hover_blink(const EditorSnapshot& state);
    void draw_rail(const EditorSnapshot& state, ImTextureID background = 0);
    void tick_collab_timeline(const EditorSnapshot& state, double now_seconds);
    bool rail_enabled() const noexcept { return true; }
    bool rail_drawers_open() const noexcept {
        return rail_selected_ >= 0 || rail_paths_open_ || clip_popup_open() ||
               studio_palette_open_ || studio_settings_open_ ||
               studio_collab_open_ || studio_swap_open();
    }
    bool studio_swap_open() const noexcept;
    bool sandbox_has_selection() const noexcept;
    bool curve_gesture_active() const noexcept {
        return curve_anim_drag_.active || curve_bezier_drag_.active ||
               curve_camera_ease_drag_.active || curve_scrubbing_ || curve_anim_scrubbing_ ||
               timeline_ruler_scrubbing_ || timeline_bar_drag_ != 0 || loop_drag_ != 0 ||
               curve_editing() ||
               (curve_view_ && curve_fullscreen_);
    }
    void clear_curve_and_anim_holds() noexcept {
        curve_anim_pending_ = {};
        curve_camera_pending_ = {};
        curve_camera_ease_hold_ = {};
        anim_.hold_kind = 0;
        clear_curve_preview();
    }
    void close_rail_drawers() noexcept {
        rail_selected_ = -1;
        rail_paths_open_ = false;
        studio_palette_open_ = false;
        studio_collab_open_ = false;
    }
    void escape_rail_drawers() noexcept;
    bool clip_popup_open() const noexcept;
    ImVec4 clip_popup_rect() const noexcept { return clip_popup_rect_; }
    static constexpr unsigned kRailTabCamera = 0;
    static constexpr unsigned kRailTabFollow = 1;
    static constexpr unsigned kRailTabBone = 2;
    static constexpr unsigned kRailTabLook = 3;
    static constexpr unsigned kRailTabExport = 4;
    static constexpr unsigned kRailTabCampaths = 5;
    static constexpr unsigned kRailTabScene = 6;
    static constexpr unsigned kRailTabRig = 7;
    static constexpr unsigned kRailTabFx = 8;
    static constexpr unsigned kRailTabSettings = 9;
    static constexpr unsigned kRailTabLibrary = 10;
    static constexpr unsigned kRailTabWeather = 11;
    static constexpr unsigned kRailTabModeStage = 12;
    static constexpr unsigned kRailTabModeCamera = 13;
    static constexpr unsigned kRailTabViewport = 14;
    static constexpr unsigned kRailTabMap = 15;
    static constexpr unsigned kRailTabs = 16;
    ImVec4 rail_tab_rect(unsigned tab) const noexcept {
        return tab < kRailTabs ? rail_tab_rects_[tab] : ImVec4();
    }
    ImVec4 rail_drawer_rect(unsigned tab) const noexcept {
        return tab < kRailTabs ? rail_drawer_rects_[tab] : ImVec4();
    }
    bool rail_scene_drawer_open() const noexcept {
        return rail_selected_ == int(kRailTabScene) || rail_selected_ == int(kRailTabLibrary);
    }
    bool rail_rig_drawer_open() const noexcept { return rail_selected_ == int(kRailTabRig); }
    int rail_mode() const noexcept { return rail_mode_; }
    bool rail_stage_layout() const noexcept { return rail_mode_ == 1; }
    void set_rail_mode(int mode, bool animate = false) noexcept;
    const std::vector<unsigned>& rail_replay_left() const noexcept { return rail_replay_left_; }
    const std::vector<unsigned>& rail_replay_right() const noexcept { return rail_replay_right_; }
    const std::vector<unsigned>& rail_stage_left() const noexcept { return rail_stage_left_; }
    const std::vector<unsigned>& rail_stage_right() const noexcept { return rail_stage_right_; }
    bool rail_drag_active() const noexcept;
    bool cancel_rail_drag() noexcept;
    // Rig drawer sticky header (screen rect, empty while not drawn), the body
    // scroll offset under it and whether its hairline shows.
    ImVec4 rail_rig_header_rect() const noexcept { return rail_rig_header_rect_; }
    float rail_rig_scroll_y() const noexcept { return rail_rig_scroll_y_; }
    bool rail_rig_hairline() const noexcept { return rail_rig_hairline_; }
    // The transport's drag offset from its dock (screen px).
    ImVec2 rail_bar_offset() const noexcept { return rail_bar_offset_; }
    bool rail_left_drawer_open() const noexcept {
        if (rail_mode_ != 1 || rail_selected_ < 0)
            return false;
        const unsigned sel = unsigned(rail_selected_);
        for (unsigned tab : rail_stage_left_)
            if (tab == sel)
                return true;
        return false;
    }
    bool rail_right_drawer_open() const noexcept {
        if (rail_mode_ != 1 || rail_selected_ < 0)
            return false;
        const unsigned sel = unsigned(rail_selected_);
        for (unsigned tab : rail_stage_right_)
            if (tab == sel)
                return true;
        return false;
    }
    void open_rail_tab(unsigned tab, bool animate = true) noexcept;
    void open_rail_rig_drawer() noexcept { open_rail_tab(kRailTabRig, true); }
    void open_rail_fx_drawer() noexcept { open_rail_tab(kRailTabFx, true); }
    float rail_body_height(unsigned tab) const noexcept {
        return tab < kRailTabs ? rail_body_height_[tab] : 0.f;
    }
    bool rail_other_drawer_open() const noexcept {
        return (rail_mode_ == 0 && ((rail_selected_ >= 0 && rail_selected_ < 6) ||
                                    rail_selected_ == int(kRailTabSettings) ||
                                    rail_selected_ == int(kRailTabWeather))) ||
               rail_paths_open_ || studio_palette_open_ || studio_collab_open_;
    }
    bool studio_whisper() const noexcept { return anim_whisper_; }
    void set_studio_whisper(bool whisper) noexcept { anim_whisper_ = whisper; }
    bool stage_floor_grid() const noexcept;
    bool anim_focus_selected() const noexcept { return anim_focus_selected_; }
    void set_anim_focus_selected(bool focus) noexcept { anim_focus_selected_ = focus; }
    bool studio_palette_open() const noexcept { return studio_palette_open_; }
    void set_studio_palette_open(bool open) noexcept { studio_palette_open_ = open; }
    bool studio_settings_open() const noexcept { return studio_settings_open_; }
    void set_studio_settings_open(bool open) noexcept { studio_settings_open_ = open; }
    ImVec4 fx_filter_well_rect() const noexcept { return fx_filter_well_rect_; }
    bool studio_collab_open() const noexcept { return studio_collab_open_; }
    void set_studio_collab_open(bool open) noexcept {
        studio_collab_open_ = open;
        studio_collab_view_ = 0;
        if (open) {
            studio_palette_open_ = studio_settings_open_ = false;
            studio_collab_focus_ = true;
            studio_collab_cursor_ = 0;
            studio_collab_query_[0] = '\0';
        }
    }
    int studio_collab_view() const noexcept { return studio_collab_view_; }
    void set_studio_collab_view(int view) noexcept {
        studio_collab_view_ = view == 1 ? 1 : 0;
        studio_collab_cursor_ = 0;
    }
    void set_studio_collab_name(const char* text) noexcept;
    void set_studio_collab_passcode(const char* text) noexcept;
    bool collab_show_cameras() const noexcept { return collab_show_cameras_; }
    bool collab_show_tags() const noexcept { return collab_show_tags_; }
    bool collab_show_locks() const noexcept { return collab_show_locks_; }
    void set_collab_presence_prefs(bool cameras, bool tags, bool locks) noexcept {
        collab_show_cameras_ = cameras;
        collab_show_tags_ = tags;
        collab_show_locks_ = locks;
    }
    bool collab_timeline_mirroring() const noexcept { return collab_tl_.mirroring; }
    void set_studio_collab_query(const char* text) noexcept;
    void set_studio_collab_code(const char* text) noexcept;
    void set_studio_collab_mode(int mode) noexcept { studio_collab_mode_ = mode == 1 ? 1 : 0; }
    struct CollabDrawn {
        int frame = -1;
        unsigned frustums = 0, tags = 0, lock_badges = 0;
        unsigned modal_rows = 0, peer_rows = 0;
        bool settings_view = false, timeline_banner = false, followers_banner = false;
        unsigned copy_timeline_buttons = 0;
    };
    const CollabDrawn& collab_drawn() const noexcept { return collab_drawn_; }
    std::uint32_t collab_drag_lock_uid() const noexcept { return collab_drag_uid_; }
    void set_post_fx_open(bool open, bool more = false);
    ImVec4 modal_rect() const noexcept { return modal_rect_; }
    float rail_chrome_alpha() const noexcept { return rail_chrome_alpha_; }
    bool sandbox_pointer_consumed() const noexcept { return sandbox_pointer_consumed_; }
    void draw_bone_picker(const EditorSnapshot& state, const PickerPortrait& portrait);
    void draw_sandbox_scene(const EditorSnapshot& state);
    void cancel_sandbox_interaction() noexcept;
    void clear_sandbox_override() noexcept;
    bool sandbox_interaction_active() const noexcept;
    bool sandbox_drag_active() const noexcept;
    ImVec4 sandbox_library_rect() const noexcept { return library_rect_; }
    int sandbox_drop_pill_frame() const noexcept;
    bool sandbox_drop_pill_foreground() const noexcept;
    bool sandbox_override_active() const noexcept;
    unsigned sandbox_page() const noexcept;
    unsigned sandbox_filter() const noexcept;
    std::size_t sandbox_visible_count() const noexcept;
    unsigned sandbox_selection() const noexcept;
    bool sandbox_disclosure(unsigned index) const noexcept;
    bool sandbox_color_popup() const noexcept { return sandbox_color_popup_; }
    unsigned sandbox_drop_source() const noexcept;
    float sandbox_drag_yaw() const noexcept;
    int sandbox_drag_light_frame() const noexcept;
    ImVec4 sandbox_favorite_rect() const noexcept;
    std::uint32_t sandbox_rig_bone_key() const noexcept;
    int sandbox_rig_hover_bone() const noexcept;
    int sandbox_rig_region() const noexcept;
    void set_sandbox_rig_show_bone(bool show) noexcept;
    bool sandbox_rig_show_bone() const noexcept;
    bool sandbox_gizmo_active() const noexcept;
    // Modal G / R / S transform (tests): whether one runs, its mode (0 Move,
    // 1 Rotate, 2 Scale), its axis lock (-1 free, 0..2 X / Y / Z), its live
    // seven values, the HUD pill rect and the frames the HUD / axis guide
    // were last drawn.
    bool sandbox_gizmo_modal() const noexcept;
    ImVec4 sandbox_header_rect(unsigned which) const noexcept;
    int sandbox_gizmo_mode() const noexcept;
    int sandbox_tool() const noexcept;
    int sandbox_hover_axis() const noexcept;
    void set_sandbox_tool(int tool) noexcept;
    int sandbox_gizmo_axis() const noexcept;
    double sandbox_gizmo_live(unsigned index) const noexcept;
    bool sandbox_gizmo_trackball() const noexcept;
    bool sandbox_fly_active() const noexcept;
    bool viewport_fly_hides_cursor() const noexcept;
    struct PipFrameRequest {
        int frame = -1;
        bool open = false;
        bool visible = false;
        bool capture_allowed = false;
        bool has_target = false;
        bool same_view = false;
        bool main_drag = false, pip_drag = false, main_fly_orbit = false;
        std::uint64_t fingerprint = 0;
        float image_width = 0;
        double fov = 0;
        camera_pip::PipCameraTarget target{};
    };
    void draw_camera_pip(const EditorSnapshot& state);
    bool pip_open() const noexcept { return pip_.open; }
    void set_pip_open(bool open) noexcept;
    void toggle_pip() noexcept { set_pip_open(!pip_.open); }
    ImVec4 pip_window_rect() const noexcept { return pip_.rect; }
    ImVec4 pip_image_rect() const noexcept { return pip_.image_rect; }
    bool pip_interaction_active() const noexcept {
        return pip_.aim_active || pip_.window_drag || pip_.resize_drag || pip_.menu_open;
    }
    bool pip_aim_active() const noexcept { return pip_.aim_active; }
    const PipFrameRequest& pip_request() const noexcept { return pip_.request; }
    bool take_pip_refresh() noexcept {
        const bool refresh = pip_.refresh_requested;
        pip_.refresh_requested = false;
        return refresh;
    }
    void set_pip_frame(ImTextureID texture, unsigned width, unsigned height, bool same_view,
                       int burst_state) noexcept {
        pip_.texture = texture;
        pip_.texture_w = width;
        pip_.texture_h = height;
        pip_.mirror = same_view;
        pip_.burst_state = burst_state;
    }
    void cancel_pip_interaction() noexcept;
    // The optimistic in-PiP aim / framing offset on top of `pose` while a
    // gesture or its commit is in flight (the 3D frustum follows it).
    bool pip_preview_offset(CameraPose& pose) const noexcept;
    void set_pip_source(camera_pip::PipSourceKind kind, std::uint32_t id) noexcept {
        pip_.kind = kind;
        pip_.source_id = id;
    }
    camera_pip::PipSourceKind pip_source_kind() const noexcept { return pip_.kind; }
    std::uint32_t pip_source_id() const noexcept { return pip_.source_id; }
    bool pip_guides() const noexcept { return pip_.guides; }
    void set_pip_guides(bool on) noexcept { pip_.guides = on; }
    double pip_live_dpitch() const noexcept { return pip_.live_dpitch + pip_.sent_dpitch; }
    double pip_live_dyaw() const noexcept { return pip_.live_dyaw + pip_.sent_dyaw; }
    double pip_live_zoom() const noexcept { return pip_.live_zoom * pip_.sent_zoom; }
    int pip_edits_sent() const noexcept { return pip_.edits_sent; }
    int pip_jumps_sent() const noexcept { return pip_.jumps_sent; }
    bool pip_jumped() const noexcept { return pip_.jumped; }
    int pip_status() const noexcept { return int(pip_.status); }
    ImVec4 pip_control_rect(unsigned which) const noexcept {
        return which < 8 ? pip_.controls[which] : ImVec4();
    }
    int sandbox_fly_steps() const noexcept;
    double sandbox_fly_speed() const noexcept;
    // Shift + Scroll Dolly Zoom during RMB flight: the locked subject distance
    // (0 while unlocked) and the number of live steps sent.
    double sandbox_fly_dolly_distance() const noexcept;
    int sandbox_fly_dolly_steps() const noexcept;
    bool sandbox_gizmo_surface() const noexcept;
    int sandbox_gizmo_surface_source() const noexcept;
    int sandbox_surface_badge_frame() const noexcept { return gizmo_surface_badge_frame_; }
    unsigned sandbox_gizmo_mods() const noexcept;
    ImVec4 sandbox_modal_hud_rect() const noexcept;
    int sandbox_modal_hud_frame() const noexcept;
    int sandbox_modal_guide_frame() const noexcept;
    std::uint32_t sandbox_transform_keys_mask() const noexcept { return sandbox_keys_mask_; }
    bool sandbox_transform_keys_live() const noexcept { return sandbox_keys_mask_ != 0; }
    std::uint32_t studio_keys_mask() const noexcept { return studio_keys_mask_; }
    // Replay loop region and bookmarks on the Kara transport (B-12,
    // dolly_rail_loop.cpp). The rects (screen px, empty when not drawn) the
    // layout regressions check, and how many loop items the last frame drew
    // (0 whenever DLYDWS01 is not available, e.g. in a Stage).
    enum ReplayLoopRect : unsigned {
        kLoopInHandle = 0,
        kLoopOutHandle,
        kLoopInPill,
        kLoopOutPill,
        kLoopTogglePill,
        kLoopClearPill,
        kLoopMarkPill,
        kLoopPrevPill,
        kLoopNextPill,
        kLoopReadout,
        kLoopResumePill,
        kLoopResumeClose,
        kLoopPauseAfterCapture,
        kLoopSpeed,
        kLoopFov,
        kLoopRectCount
    };
    ImVec4 replay_loop_rect(unsigned slot) const noexcept {
        return slot < kLoopRectCount ? loop_rects_[slot] : ImVec4();
    }
    unsigned replay_loop_items() const noexcept { return loop_items_; }
    // Test hook: the Replay / Campaths timeline view (ticks or shot seconds)
    // the next transport frame applies once.
    void set_timeline_view_for_test(float start, float end) noexcept {
        timeline_view_request_[0] = start;
        timeline_view_request_[1] = end;
    }
    int sandbox_ring_hover() const noexcept;
    ImVec4 sandbox_axis_tip(unsigned axis) const noexcept;
    bool sandbox_ring_active() const noexcept;
    ImVec4 sandbox_ring_angles() const noexcept;
    bool sandbox_quick_group(unsigned group) const noexcept;
    ImVec4 sandbox_clip_rect(unsigned which) const noexcept;
    ImVec4 sandbox_rig_rect(unsigned which) const noexcept;
    ImVec4 sandbox_shadow_rect(unsigned which) const noexcept;
    ImVec4 sandbox_key_rect(unsigned which) const noexcept;
    int sandbox_rig_page() const noexcept;
    rig::ClothSettings sandbox_cloth_shown() const noexcept;
    int sandbox_pose_section() const noexcept;
    void set_sandbox_pose_section(int section) noexcept;
    int sandbox_hand_side() const noexcept;
    float anim_chain_blend() const noexcept;
    int sandbox_detail_shown(unsigned detail) const noexcept;
    int sandbox_ik_limb() const noexcept;
    ImVec2 sandbox_ik_hover() const noexcept;
    bool sandbox_ik_drag_active() const noexcept;
    ImVec4 sandbox_ik_live() const noexcept;
    rig::LimbIk sandbox_ik_shown() const noexcept;
    unsigned sandbox_clip_visible() const noexcept;
    bool sandbox_clip_favorite(std::uint32_t id) const noexcept;
    int sandbox_clip_cursor() const noexcept;
    bool sandbox_clip_freezing() const noexcept;
    void set_sandbox_clip_category(int category) noexcept;
    ImVec4 clip_popup_widget_rect(unsigned which) const noexcept;
    bool clip_popup_preview_open() const noexcept;
    unsigned clip_popup_visible() const noexcept;
    int clip_popup_badge_count(unsigned facet) const noexcept;
    int clip_popup_category_count(unsigned facet) const noexcept;
    std::uint32_t clip_popup_focus() const noexcept;
    std::uint32_t clip_popup_selected() const noexcept;
    ImVec4 clip_popup_orbit() const noexcept;
    ImVec4 clip_popup_joint(unsigned kept) const noexcept;
    unsigned clip_popup_stick_bones() const noexcept;
    double clip_popup_clock() const noexcept;
    void set_clip_popup_search(const char* text) noexcept;
    bool sandbox_orbit_active() const noexcept;
    ImVec4 sandbox_orbit_pivot() const noexcept;
    void reset_guides() noexcept {
        guide_geometry.line_count = guide_geometry.label_count = 0;
        blocking_ = BlockingDrawn{};
        anim_frustum_.line_count = 0;
        anim_frustum_.tag_visible = false;
    }
    // Free-cam Anim camera frustum (tests): the projected wireframe of the
    // camera path evaluated at the Anim clock, drawn while the Anim dock is open
    // and Camera Lock is off.
    const VisualizationFrustum& anim_camera_frustum() const noexcept { return anim_frustum_; }
    double anim_camera_frustum_time() const noexcept { return anim_frustum_time_; }
    const char* anim_camera_frustum_tag() const noexcept { return anim_frustum_tag_; }
    int curve_source() const noexcept { return curve_source_; }
    void set_curve_source(int source) noexcept { curve_source_ = source >= 0 && source < 4 ? source : 0; }
    bool curve_normalize() const noexcept { return curve_normalize_; }
    bool curve_fullscreen() const noexcept { return curve_fullscreen_; }
    void set_curve_fullscreen(bool full) noexcept { curve_fullscreen_ = full; }
    ImVec4 curve_fullscreen_rect() const noexcept { return curve_fullscreen_rect_; }
    unsigned curve_anim_channel() const noexcept { return curve_anim_channel_[curve_source_ == 3 ? 1 : 0]; }
    void set_curve_anim_channel(unsigned channel) noexcept { curve_anim_channel_[curve_source_ == 3 ? 1 : 0] = channel; }
    int curve_anim_key() const noexcept { return curve_anim_key_; }
    ImVec4 curve_source_rect() const noexcept { return curve_source_rect_; }
    ImVec4 curve_normalize_rect() const noexcept { return curve_normalize_rect_; }
    ImVec4 curve_ease_rect(unsigned i) const noexcept { return i < 3 ? curve_ease_rects_[i] : ImVec4(); }
    ImVec4 curve_ease_auto_rect() const noexcept { return curve_ease_auto_rect_; }
    ImVec4 curve_group_rect(unsigned i) const noexcept { return i < 4 ? curve_group_rects_[i] : ImVec4(); }
    int curve_speed_selected() const noexcept { return speed_sel_; }
    void set_curve_speed_selected(int index) noexcept {
        speed_sel_ = index;
        speed_seen_time_ = -1;
        speed_pending_time_ = -1;
        speed_pending_frames_ = 0;
    }
    bool curve_speed_dragging() const noexcept { return speed_drag_.active; }
    ImVec4 curve_speed_rect(unsigned i) const noexcept { return i < 6 ? speed_rects_[i] : ImVec4(); }
    ImVec2 curve_speed_key_point(std::size_t index) const noexcept {
        return index < speed_points_.size() ? speed_points_[index] : ImVec2();
    }
    ImVec4 curve_anim_plot_rect() const noexcept { return curve_anim_plot_rect_; }
    ImVec2 curve_anim_key_point(std::size_t index) const noexcept {
        return index < curve_anim_points_.size() ? curve_anim_points_[index] : ImVec2();
    }
    bool curve_anim_dragging() const noexcept { return curve_anim_drag_.active; }
    ImVec2 curve_bezier_point(unsigned handle) const noexcept {
        return handle < 3 ? curve_bezier_points_[handle] : ImVec2();
    }
    bool curve_bezier_dragging() const noexcept { return curve_bezier_drag_.active; }
    int curve_bezier_segment() const noexcept { return curve_bezier_drag_.segment; }
    float curve_bezier_draft(unsigned i) const noexcept {
        return i < 4 ? curve_bezier_drag_.handles[i] : 0.0f;
    }
    bool curve_anim_commit_pending() const noexcept { return curve_anim_pending_.active; }
    bool curve_camera_commit_pending() const noexcept { return curve_camera_pending_.active; }
    ImVec2 curve_camera_handle_point(unsigned handle) const noexcept {
        return handle < 3 ? curve_camera_handle_points_[handle] : ImVec2();
    }
    bool curve_camera_ease_dragging() const noexcept { return curve_camera_ease_drag_.active; }
    int curve_camera_ease_segment() const noexcept { return curve_camera_ease_drag_.segment; }
    double curve_camera_ease_handle(unsigned i) const noexcept {
        return i < 4 ? curve_camera_ease_drag_.handles[i] : 0.0;
    }
    bool curve_camera_ease_held() const noexcept { return curve_camera_ease_hold_.active; }
    std::uint32_t curve_camera_ease_held_word() const noexcept { return curve_camera_ease_hold_.word; }
    const std::vector<ImVec2>& curve_camera_draft_line() const noexcept { return curve_camera_draft_line_; }
    bool anim_shortcuts_live() const noexcept { return anim_.shortcuts_live; }
    std::uint32_t scene_clipboard_uid() const noexcept { return scene_clipboard_uid_; }
    double curve_anim_view_low() const noexcept { return curve_anim_view_[0]; }
    double curve_anim_view_high() const noexcept { return curve_anim_view_[1]; }
    double curve_anim_time_start() const noexcept { return curve_anim_time_view_[0]; }
    double curve_anim_time_end() const noexcept { return curve_anim_time_view_[1]; }
    ImVec4 curve_fit_rect() const noexcept { return curve_fit_rect_; }
    bool anim_key_hold_active() const noexcept { return anim_.hold_kind != 0; }
    const char* curve_value_pill() const noexcept { return curve_value_pill_; }
    unsigned curve_sources_available() const noexcept { return curve_sources_mask_; }
    bool curve_ease_key_live() const noexcept { return curve_ease_key_live_; }
    bool stage_map_events_paused() const noexcept { return stage_map_events_paused_; }
    void set_stage_map_events_paused(bool paused) noexcept { stage_map_events_paused_ = paused; }
    ImVec4 stage_map_events_rect() const noexcept { return stage_map_events_rect_; }
    ImVec4 exposure_pin_rect() const noexcept { return exposure_pin_rect_; }
    ImVec4 ambient_particles_rect() const noexcept { return ambient_particles_rect_; }
    std::size_t guide_lines() const noexcept { return guide_geometry.line_count; }
    std::size_t guide_labels() const noexcept { return guide_geometry.label_count; }
    float timeline_x0() const noexcept { return timeline_x0_; }
    float timeline_x1() const noexcept { return timeline_x1_; }
    float timeline_y() const noexcept { return timeline_y_; }
    std::uint64_t timeline_drags() const noexcept { return timeline_drags_; }
    float timeline_view_start() const noexcept { return timeline_view_start_; }
    float timeline_view_end() const noexcept { return timeline_view_end_; }
    unsigned timeline_mode() const noexcept {
        return anim_view_ ? 3u : curve_view_ ? 2u : lite_campath_timeline_ ? 1u : 0u;
    }
    void set_dock_mode(unsigned mode) noexcept;
    bool stage_ui() const noexcept { return stage_ui_; }
    void sync_stage(const EditorSnapshot& state) noexcept;
    // Anim dock diagnostics (screen px): 0 dock, 1 Play, 2 Loop, 3 time, 4 + Key Pose,
    // 5 + Key Move, 6 + Add Clip, 7 Delete, 8 info, 9 ruler, 10 lanes, 11 Blend,
    // 12 the first crossfade band, 13 Auto-Key, 14 the zoom / scroll bar's trough,
    // 15 its thumb, 16 the vertical lane scrollbar's trough and 17 its thumb (both
    // empty while the lanes fit), 18 the top-edge resize grip pill, 19 the Camera
    // lane's Camera Lock pill, 20 the first camera diamond drawn, 21 the
    // Camera lane's Guides pill (empty unless the Cam lock is on), 22 the
    // Camera lane's label text, 23 the Stage FX lane's + FX pill, 24 the first
    // FX strip drawn, 25 the Browse FX popup, 26 the Camera lane's camera
    // selector pill (the edited camera, 22 is the same pill), 27 the first cut strip
    // drawn on the Cuts lane, 28 the ruler gutter's Trails pill and 29 its
    // Ghosts pill; and what the last frame painted.
    ImVec4 anim_rect(unsigned index) const noexcept {
        return index == 12 ? anim_.overlap_rect : index < kAnimRects ? anim_.rects[index] : ImVec4();
    }
    bool anim_vbar_dragging() const noexcept { return anim_.vbar_drag; }
    double anim_view_start() const noexcept { return anim_.view_start; }
    double anim_view_end() const noexcept { return anim_.view_end; }
    float anim_scroll() const noexcept { return anim_.scroll; }
    bool anim_panning() const noexcept { return anim_.pan_active; }
    bool anim_loop_shown() const noexcept { return anim_.loop_shown; }
    bool anim_autokey_shown() const noexcept { return anim_.autokey_shown; }
    int anim_trims_drawn() const noexcept { return anim_.trims_drawn; }
    int anim_crossfades_drawn() const noexcept { return anim_.crossfades_drawn; }
    int anim_fx_crossfades_drawn() const noexcept { return anim_.fx_crossfades_drawn; }
    int anim_fx_strips_drawn() const noexcept { return anim_.fx_strips_drawn; }
    int anim_fx_lanes_drawn() const noexcept { return anim_.fx_lanes_drawn; }
    int anim_fx_selected() const noexcept { return anim_.sel_kind == 5 ? anim_.sel_index : -1; }
    int anim_selection_count() const noexcept {
        return !anim_.multi_sel.empty() ? int(anim_.multi_sel.size())
                                        : (anim_.sel_kind != 0 && anim_.sel_index >= 0 ? 1 : 0);
    }
    bool anim_drag_snapped() const noexcept { return anim_.drag_snap_active; }
    double anim_drag_snap_time() const noexcept { return anim_.drag_snap_time; }
    void open_fx_browser() noexcept;
    bool fx_browser_open() const noexcept;
    ImVec4 fx_browser_rect(unsigned index) const noexcept;
    ImVec4 dock_mode_rect(unsigned index) const noexcept { return index < 4 ? dock_mode_rects_[index] : ImVec4(); }
    float anim_playhead_x() const noexcept { return anim_.playhead_x; }
    float anim_loop_end_x() const noexcept { return anim_.loop_end_x; }
    float anim_loop_in_x() const noexcept { return anim_.loop_in_x; }
    bool anim_loop_range_custom() const noexcept { return anim_.loop_range_custom; }
    double anim_loop_in() const noexcept { return anim_.loop_in; }
    double anim_loop_out() const noexcept { return anim_.loop_out; }
    bool anim_scrub_snapped() const noexcept { return anim_.scrub_snapped; }
    bool anim_snap_shown() const noexcept { return anim_.snap_shown; }
    double anim_scrub_time() const noexcept { return anim_.scrub_time; }
    bool anim_replay_sync() const noexcept { return anim_.replay_sync; }
    void set_anim_replay_sync(bool on) noexcept { anim_.replay_sync = on; }
    bool anim_replay_sync_playing() const noexcept { return anim_.replay_sync_playing; }
    ImVec4 anim_replay_sync_rect() const noexcept { return anim_.replay_sync_rect; }
    bool anim_replay_scrub_settling() const noexcept;
    int anim_drag() const noexcept { return anim_.drag; }
    int anim_selection_kind() const noexcept { return anim_.sel_kind; }
    int anim_selection_index() const noexcept { return anim_.sel_index; }
    // The Camera lane: the Camera Lock pill as drawn and the camera diamonds
    // painted last frame.
    bool anim_camera_lock_shown() const noexcept { return anim_.camera_lock_shown; }
    // Camera Preview: whether its Guides pill shows the viewport guides, the
    // pill as drawn, and whether the preview is clean (Cam lock on, Guides
    // off: no camera path guides and no scene overlays).
    bool anim_camera_preview_guides() const noexcept { return anim_.camera_preview_guides; }
    void set_anim_camera_preview_guides(bool on) noexcept { anim_.camera_preview_guides = on; }
    bool anim_free_guides() const noexcept { return anim_.free_guides; }
    void set_anim_free_guides(bool on) noexcept { anim_.free_guides = on; }
    bool anim_guides_shown() const noexcept { return anim_.guides_shown; }
    bool local_camera_preview_clean() const noexcept;
    bool camera_preview_clean() const noexcept;
    int anim_camera_diamonds_drawn() const noexcept { return anim_.camera_diamonds_drawn; }
    bool anim_cuts_lane_shown() const noexcept { return anim_.cuts_lane_shown; }
    int anim_cut_strips_drawn() const noexcept { return anim_.cut_strips_drawn; }
    int anim_cut_blend_wedges_drawn() const noexcept { return anim_.cut_blend_wedges_drawn; }
    ImVec4 anim_cut_blend_handle() const noexcept { return anim_.cut_blend_handle; }
    int anim_cut_selected() const noexcept { return anim_.sel_kind == 8 ? anim_.sel_index : -1; }
    bool anim_camera_menu_open() const noexcept { return anim_.camera_menu_open; }
    bool anim_empty_camera_hint() const noexcept { return anim_.empty_camera_hint; }
    bool anim_cuts_expanded() const noexcept { return anim_.cuts_expanded; }
    void set_anim_cuts_expanded(bool on) noexcept { anim_.cuts_expanded = on; }
    int anim_cut_cards_drawn() const noexcept { return anim_.cut_cards_drawn; }
    int anim_cut_thumbs_drawn() const noexcept { return anim_.cut_thumbs_drawn; }
    bool anim_waveform_open() const noexcept { return anim_.wave_open; }
    void set_anim_waveform_open(bool on) noexcept { anim_.wave_open = on; }
    bool anim_face_bar_open() const noexcept { return anim_.face_bar_open; }
    void set_anim_face_bar_open(bool on) noexcept { anim_.face_bar_open = on; }
    float anim_audio_drawer_height() const noexcept { return anim_.drawer_h; }
    bool anim_audio_menu_open() const noexcept { return anim_.audio_menu_open; }
    ImVec4 anim_audio_button_rect() const noexcept { return anim_.audio_button_rect; }
    ImVec4 anim_waveform_rect() const noexcept { return anim_.wave_rect; }
    ImVec4 anim_voice_rect() const noexcept { return anim_.voice_rect; }
    ImVec4 anim_face_bar_rect() const noexcept { return anim_.face_rect; }
    int anim_beat_pins_drawn() const noexcept { return anim_.beat_pins_drawn; }
    int anim_marker_flags_drawn() const noexcept { return anim_.marker_flags_drawn; }
    int anim_beat_lines_drawn() const noexcept { return anim_.beat_lines_drawn; }
    int anim_wave_bars_drawn() const noexcept { return anim_.wave_bars_drawn; }
    int anim_face_bars_drawn() const noexcept { return anim_.face_bars_drawn; }
    ImVec4 anim_marker_rect(int index) const noexcept {
        return index >= 0 && index < kAnimMarkerRects ? anim_.marker_rects[index] : ImVec4();
    }
    int anim_marker_drag_index() const noexcept {
        return anim_.drag != 0 ? anim_.marker_drag_index : -1;
    }
    double anim_marker_draft() const noexcept { return anim_.marker_draft; }
    int anim_marker_labels_drawn() const noexcept { return anim_.marker_labels_drawn; }
    bool anim_marker_hairline() const noexcept { return anim_.marker_hair_x >= 0.0f; }
    bool anim_marker_menu_open() const noexcept { return anim_.marker_menu_open; }
    bool anim_marker_rename_open() const noexcept { return anim_.marker_rename_open; }
    int anim_loop_hover() const noexcept { return anim_.loop_hover; }
    bool anim_wave_hi_res() const noexcept { return anim_.wave_hi_res; }
    ImVec4 anim_marker_menu_rect(int item) const noexcept {
        return item >= 0 && item < 3 ? anim_.marker_menu_rects[item] : ImVec4();
    }
    bool anim_motion_trails() const noexcept { return anim_.motion_trails; }
    void set_anim_motion_trails(bool on) noexcept { anim_.motion_trails = on; }
    bool anim_onion_ghosts() const noexcept { return anim_.onion_ghosts; }
    void set_anim_onion_ghosts(bool on) noexcept { anim_.onion_ghosts = on; }
    int blocking_trail_segments() const noexcept { return blocking_.trail_segments; }
    int blocking_trail_ticks() const noexcept { return blocking_.trail_ticks; }
    int blocking_ghost_bones() const noexcept { return blocking_.ghost_bones; }
    float anim_dock_height() const noexcept;
    ImVec4 scene_transport_guard(const EditorSnapshot& state, ImVec2 display, float scale) const;
    // Screen y of the bottom dock's top edge this frame (the transport, the
    // curve view, the Anim dock or the Whisper Bar, with its drag offset); the
    // display height when the dock fills the screen (full-screen curves).
    float rail_bottom_dock_top(const EditorSnapshot& state, ImVec2 display, float scale) const;
    void set_anim_dock_height(float height) noexcept {
        anim_.height = height;
        anim_.user_resized = true;
    }
    void cancel_anim_interaction() noexcept;
    void stop_anim_transport() noexcept;
    void stop_anim_audio_sync() noexcept;
    ImVec2 position_graph_selected_point() const noexcept { return position_graph_selected_point_; }
    int curve_group() const noexcept { return curve_group_; }
    bool curve_compare() const noexcept { return curve_compare_; }
    unsigned curve_lane_count() const noexcept { return curve_lane_count_; }
    double curve_view_start() const noexcept { return curve_view_start_; }
    double curve_view_end() const noexcept { return curve_view_end_; }
    bool curve_showing_last_graph() const noexcept { return curve_showing_last_; }
    bool curve_editing() const noexcept { return position_graph_dragging_ || position_value_editing_ || tangent_dragging_ || tangent_value_editing_; }
    std::uint32_t curve_before_revision() const noexcept { return curve_before_ ? curve_before_->project_revision() : 0; }
    std::uint64_t curve_before_session() const noexcept { return curve_before_ ? curve_before_->session_id() : 0; }
    ImVec4 curve_plot_rect(unsigned channel) const noexcept { return channel < 7 ? curve_plot_rects_[channel] : ImVec4(); }
    ImVec4 curve_value_rect() const noexcept { return curve_value_rect_; }
    ImVec4 curve_frame_all_rect() const noexcept { return curve_frame_all_rect_; }
    ImVec4 curve_axis_rect(unsigned channel) const noexcept { return channel<7 ? curve_axis_rects_[channel] : ImVec4(); }
    ImVec4 curve_graphs_rect() const noexcept { return curve_graphs_rect_; }
    bool curve_group_controls_visible() const noexcept { return curve_group_controls_visible_; }
    bool curve_lane_compact_axes(unsigned group) const noexcept { return group<3 && curve_lane_compact_axes_[group]; }
    ImVec2 curve_selected_point(unsigned channel) const noexcept { return channel < 7 ? curve_selected_points_[channel] : ImVec2(); }
    ImVec2 curve_draft_point() const noexcept { return curve_draft_point_; }
    bool curve_draft_outside() const noexcept { return curve_draft_outside_; }
    int curve_snapped_neighbor() const noexcept { return curve_snapped_neighbor_; }
    double curve_draft_value() const noexcept { return position_graph_draft_; }
    double curve_scale_low(unsigned channel) const noexcept { return channel<7 ? curve_scales_[channel].low : 0; }
    double curve_scale_high(unsigned channel) const noexcept { return channel<7 ? curve_scales_[channel].high : 0; }
    ImVec2 curve_before_selected_point(unsigned channel) const noexcept { return channel < 7 ? curve_before_points_[channel] : ImVec2(); }
    double curve_before_display_offset(unsigned channel) const noexcept { return channel < 7 ? curve_before_offsets_[channel] : 0; }
    double curve_before_value(unsigned channel, unsigned index) const noexcept {
        return curve_before_ && channel < 7 && index < curve_before_->graph_keys().size()
            ? curve_before_->graph_keys()[index].authored_pose[channel] : 0;
    }
    ImVec2 curve_tangent_point(unsigned side) const noexcept { return side<2 ? tangent_points_[side] : ImVec2(); }
    ImVec4 curve_tangent_mode_rect() const noexcept { return tangent_mode_rect_; }
    ImVec4 curve_tangent_value_rect(unsigned side) const noexcept { return side<2 ? tangent_value_rects_[side] : ImVec4(); }

private:
    bool rail_drawing_ = false, rail_paths_open_ = false, rail_picker_mode_ = false;
    int rail_selected_ = -1;
    int rail_mode_ = 0;
    bool rail_mode_initialized_ = false;
    std::vector<unsigned> rail_replay_left_{0, 1, 2, 3, 11, 15, 5};
    std::vector<unsigned> rail_replay_right_{12, 14, 4};
    std::vector<unsigned> rail_stage_left_{6, 10, 11, 8, 7};
    std::vector<unsigned> rail_stage_right_{13, 14, 15, 4};
    bool layout_loaded_from_ini_ = false;
    int section_layout_schema_ = 0;
    int rail_mode_saved_open_[2]{-1, -1};
    bool rail_mode_saved_paths_[2]{false, false};
    float rail_body_height_[kRailTabs]{654, 390, 520, 536, 399, 480, 520,
                                       560, 444, 210, 520, 520, 65,  65,  65, 520};
    ImVec4 rail_tab_rects_[kRailTabs]{};
    ImVec4 rail_drawer_rects_[kRailTabs]{};
    float rail_chrome_alpha_ = 1.f;
    bool sandbox_pointer_consumed_ = false;
    std::uint32_t sandbox_keys_mask_ = 0;
    std::uint32_t studio_keys_mask_ = 0;
    bool sandbox_color_popup_ = false;
    ImVec2 rail_paths_position_{}, rail_paths_size_{};
    ImVec2 rail_bar_offset_{};
    ImVec4 rail_rig_header_rect_{};
    float rail_rig_header_height_ = 0, rail_rig_scroll_y_ = 0;
    bool rail_rig_hairline_ = false;
    ImVec4 rail_track_rect_{};
    ImTextureID rail_background_ = 0;
    ImFont* rail_font_ = nullptr;
    ImFont* rail_heading_ = nullptr;
    ImFont* rail_medium_ = nullptr;
    ImFont* rail_small_ = nullptr;
    ImFont* rail_chip_ = nullptr;
    ImFont* rail_label_ = nullptr;
    ImFont* rail_loading_title_ = nullptr;
    ImTextureID shader_notice_icon_ = 0;
    ImTextureID shader_notice_chalk_ = 0;
    double shader_notice_start_ = -1.0;
    double hero_take_notice_start_ = -1.0;
    float rail_font_px_[6]{};
    float rail_font_dpi_=1;
    float rail_display_dpi_ = 0.0f;
    std::shared_ptr<RailDesignState> rail_design_;
    void draw_kara_drawer(const EditorSnapshot& state, unsigned tab, bool measuring = false);
    void draw_kara_section_card(const EditorSnapshot& state, int section_idx, bool floating,
                                bool measuring, int tab_for_slot = -1, int col_for_slot = 0,
                                int order_for_slot = 0);
    void draw_stage_sandbox_section(const EditorSnapshot& state, int section_idx, bool floating,
                                    bool measuring);
    void draw_stage_rig_section(const EditorSnapshot& state, int section_idx, bool floating,
                                bool measuring);
    void draw_campaths_tab(const EditorSnapshot& state, bool measuring);
    void draw_kara_floating_sections(const EditorSnapshot& state, float scale, float font_scale);
    void draw_kara_section_context_menu();
    void update_kara_section_drag(const EditorSnapshot& state, float scale, float font_scale);
    void draw_rig_drawer(const EditorSnapshot& state, bool measuring, bool header = false);
    void draw_clip_popup(const EditorSnapshot& state);
    void draw_fx_browser(const EditorSnapshot& state);
    void draw_stage_fx_browser_column(const EditorSnapshot& state, bool measuring,
                                      bool show_title = true);
    ImVec4 clip_popup_rect_{};
    ImVec4 library_rect_{};
    // The docked transport height (screen px), whatever its drag offset.
    float docked_transport_height(const EditorSnapshot& state) const;
    float docked_transport_height(const EditorSnapshot& state, float scale) const;
    void update_viewport_orbit(const EditorSnapshot& state, bool over_chrome);
    void update_viewport_fly(const EditorSnapshot& state, bool over_chrome, bool cancel);
    void sync_sandbox_selection(const SceneSandboxConfig& scene, unsigned scene_count,
                                bool published, double now);
    void clear_sandbox_selection(const SceneSandboxConfig* scene, double now) noexcept;
    void draw_kara_transport(const EditorSnapshot& state);
    void draw_replay_loop_handles(const EditorSnapshot& state, const ReplayLoopFrame& frame);
    bool draw_replay_loop_lane(const EditorSnapshot& state, const ReplayLoopFrame& frame,
                               bool& seeked);
    void draw_replay_loop_minimap(const ReplayLoopFrame& frame);
    void draw_replay_loop_pills(const EditorSnapshot& state, const ReplayLoopFrame& frame);
    void draw_replay_loop_marker_popup(const EditorSnapshot& state);
    std::int64_t replay_loop_cursor_tick(const EditorSnapshot& state) const noexcept {
        return lite_replay_dragging_ ? lite_replay_cursor_ : std::int64_t(state.tick);
    }
    std::shared_ptr<const demo_workspace_wire::Snapshot> loop_ws_;
    int loop_drag_ = 0;
    std::int64_t loop_drag_tick_ = 0;
    bool loop_popup_request_ = false, loop_popup_focus_ = false;
    std::uint32_t loop_popup_tick_ = 0;
    int loop_popup_color_ = 0;
    char loop_popup_label_[demo_workspace_wire::kLabelBytes + 1]{};
    ImVec4 loop_rects_[kLoopRectCount]{};
    unsigned loop_items_ = 0;
    float timeline_view_request_[2]{};
    void draw_bone_picker_controls(const EditorSnapshot& state, const PickerPortrait& portrait);
    template <class Controls>
    void draw_rail_picker(const EditorSnapshot& state, float bar_offset, Controls&& controls);
    void remap_panel_colors(ImGuiStyle& style) const;
    ImVec4 panel_color(unsigned rgb, float alpha = 1.0f) const;
    bool reduced_motion_ = false;
    void save_layout();
    unsigned previous_camera_total_ = 0, camera_row_page_ = 0;
    unsigned camera_pending_first_ = ~0u, camera_pending_page_ = 0;
    std::uint32_t camera_pending_revision_ = 0;
    double camera_pending_at_ = -10;
    bool have_camera_total_ = false, cinematic_preparing_ = false;
    std::uint32_t cinematic_revision_ = 0, cinematic_token_ = 0;
    std::wstring layout_file_;
    std::string layout_last_saved_;
    std::wstring layout_unsaved_file_;
    std::string layout_unsaved_;
    bool layout_save_requested_ = false;
    bool layout_save_failed_ = false;
    RetryBackoff layout_save_backoff_{};
    static void* read_layout_open(ImGuiContext*, ImGuiSettingsHandler*, const char*);
    static void read_layout_line(ImGuiContext*, ImGuiSettingsHandler*, void*, const char*);
    static void write_layout(ImGuiContext*, ImGuiSettingsHandler*, ImGuiTextBuffer*);
    bool lite_mode_ = false;
    int lite_page_ = 0, lite_pending_page_ = -1;
    int lite_tick_step_ = 1;
    bool lite_campath_timeline_ = false, lite_replay_dragging_ = false;
    std::int64_t lite_replay_cursor_ = 0;
    bool lite_tick_editing_ = false, lite_fov_editing_ = false;
    char lite_tick_draft_[32]{};
    float lite_fov_draft_ = 90;
    float lite_shot_time_ = 0;
    double lite_shot_playhead_ = -1, lite_shot_duration_ = -1;
    std::int64_t lite_replay_total_seen_ = -1;
    bool lite_replay_ready_seen_ = false, lite_replay_fit_pending_ = true;
    unsigned lite_replay_events_status_seen_ = 0;
    std::uint32_t lite_shot_revision_ = 0;
    std::uint32_t lite_arrive_revision_ = 0, lite_arrive_first_ = 0;
    float lite_arrive_drafts_[kEditorCameraListCount]{};
    bool lite_arrive_editing_[kEditorCameraListCount]{};
    std::uint32_t lite_arrive_edit_revisions_[kEditorCameraListCount]{};
    std::uint32_t lite_clear_revision_ = 0;
    float lite_bank_drafts_[kEditorCameraListCount]{};
    bool lite_bank_editing_[kEditorCameraListCount]{};
    bool bank_release_pending_ = false;
    std::uint32_t bank_sent_revision_ = 0, bank_release_index_ = 0;
    float bank_sent_value_ = 0, bank_release_value_ = 0;
    double bank_anchor_time_ = 0;
    bool pause_capture_pending_value_ = false;
    std::uint64_t pause_capture_pending_until_ = 0;
    bool position_graph_dragging_ = false;
    bool position_value_editing_ = false, position_graph_escape_ = false;
    int position_graph_axis_ = 0;
    std::uint32_t position_graph_revision_ = 0, position_graph_index_ = 0;
    double position_graph_time_ = 0, position_graph_original_ = 0, position_graph_draft_ = 0;
    float position_graph_mouse_y_ = 0, position_graph_units_per_pixel_ = 1;
    ImVec2 position_graph_selected_point_{};
    bool curve_view_ = false, curve_compare_ = false, curve_show_before_ = false;
    std::uint32_t curve_preview_token_ = 0, curve_preview_index_ = 0;
    CameraPose curve_preview_anchor_{};
    double curve_preview_sent_at_ = -1e30;
    void start_curve_preview(const VisualizationPath&,unsigned index,unsigned channel);
    void clear_curve_preview() noexcept;
    bool curve_fit_pending_ = true, curve_resize_pending_ = false, curve_panning_ = false;
    int curve_group_ = 0, curve_axes_[3]{0, 4, 6};
    unsigned curve_lanes_ = 3, curve_lane_count_ = 1;
    std::uint64_t curve_session_ = 0, curve_edit_session_ = 0;
    bool tangent_dragging_ = false, tangent_value_editing_ = false;
    unsigned tangent_side_ = 0, tangent_axis_ = 0, tangent_mode_ = 0;
    std::uint32_t tangent_revision_ = 0, tangent_index_ = 0;
    std::uint64_t tangent_session_ = 0;
    double tangent_time_ = 0, tangent_draft_[2]{}, tangent_original_[2]{};
    double tangent_dt_ = 0, tangent_units_per_pixel_ = 0;
    float tangent_mouse_y_ = 0;
    ImVec2 tangent_points_[2]{};
    ImVec4 tangent_mode_rect_{}, tangent_value_rects_[2]{};
    double curve_view_start_ = 0, curve_view_end_ = 1, curve_duration_seen_ = -1, curve_start_seen_ = 0;
    std::size_t curve_key_count_seen_ = 0;
    double curve_pan_mouse_ = 0, curve_pan_start_ = 0, curve_pan_end_ = 1;
    double curve_angle_seed_[2]{}, curve_before_offsets_[7]{};
    bool curve_angle_seeded_ = false, curve_angles_unwrapped_ = false;
    struct CurveScale { double low = 0, high = 1; bool fitted = false; std::uint32_t revision = 0; };
    CurveScale curve_scales_[7]{};
    ImVec4 curve_plot_rects_[7]{};
    ImVec4 curve_value_rect_{};
    ImVec4 curve_frame_all_rect_{};
    ImVec4 curve_axis_rects_[7]{}, curve_graphs_rect_{};
    bool curve_group_controls_visible_ = true, curve_lane_compact_axes_[3]{};
    bool curve_value_pending_ = false, curve_frame_after_value_ = false;
    std::uint32_t curve_value_pending_revision_ = 0;
    std::uint64_t curve_value_pending_session_ = 0;
    double curve_value_pending_until_ = 0;
    ImVec2 curve_selected_points_[7]{};
    ImVec2 curve_draft_point_{};
    bool curve_draft_outside_ = false;
    int curve_snapped_neighbor_ = -1;
    ImVec2 curve_before_points_[7]{};
    std::shared_ptr<const VisualizationPath> curve_before_;
    void draw_curve_workspace(const EditorSnapshot& state, const EditorCameraList& list);
    void draw_curve_anim_workspace(const EditorSnapshot& state, const EditorCameraList& list);
    void draw_curve_speed_workspace(const EditorSnapshot& state, const EditorCameraList& list);
    void send_curve_undo_redo(std::uint32_t revision, bool redo);
    void toggle_curve_playback(const EditorSnapshot& state, const EditorCameraList& list,
                               const anim::Timeline* stage_tl, bool can_stage_play,
                               bool can_replay_play, bool can_stop_replay, bool rewind_stage_end);
    void poll_curve_cinematic_prepare(const EditorSnapshot& state, const EditorCameraList& list,
                                      bool matching, bool locked);
    bool poll_overlay_space(const EditorSnapshot& state, ImGuiID owner, bool ready) const;
    bool draw_dock_modes();
    void draw_anim_workspace(const EditorSnapshot& state);
    bool anim_view_ = false;
    bool stage_ui_ = false;
    std::uint64_t anim_session_ = 0;
    ImVec4 dock_mode_rects_[4]{};
    static constexpr unsigned kAnimRects = 32;
    static constexpr int kAnimMarkerRects = 64;
    struct AnimDock {
        float height = 240.0f;
        float auto_content_h = 0.0f;
        bool user_resized = false;
        float tool_glide_x = 0.0f;
        bool tool_glide_init = false;
        int drag = 0, drag_index = -1;
        int sel_kind = 0, sel_index = -1;
        double sel_camera_time = 0;
        std::uint32_t sel_fx_id = 0;
        int menu_kind = 0, menu_index = -1;
        double menu_time = 0;
        int menu_speed_index = -1;
        float menu_speed = 1.0f;
        // Camera rename (##anim-cam-rename): the camera, its draft name (23
        // UTF-8 bytes at most), the request to open the popup next frame and
        // whether its field takes keyboard focus.
        std::uint32_t cam_rename_id = 0;
        char cam_rename[24]{};
        bool cam_rename_request = false;
        bool cam_rename_focus = false;
        double camera_origin = 0, camera_draft = 0;
        bool camera_lock_shown = false;
        // The Camera lane's Guides pill: off hides the camera path guides and
        // every scene viewport overlay. Camera Preview (Cam lock) and free
        // staging keep their own choice: the preview starts clean, free
        // staging starts with guides.
        bool camera_preview_guides = false;
        bool free_guides = true;
        bool guides_shown = false;
        int camera_diamonds_drawn = 0;
        float press_x = 0;
        bool moved = false;
        double scrub_time = 0;
        bool scrub_snapped = false, snap_shown = false;
        float loop_end_x = 0;
        float loop_in_x = 0;
        bool loop_range_custom = false;
        double loop_in = 0.0, loop_out = 0.0;
        double loop_origin_in = 0.0, loop_origin_out = 0.0;
        std::set<std::uint32_t> collapsed_uids;
        float origin_time = 0, draft_time = 0;
        int hold_kind = 0, hold_index = -1;
        double hold_time = 0, hold_until = 0;
        std::uint32_t hold_sequence = 0;
        anim::Strip origin_strip{}, draft_strip{};
        bool time_editing = false, time_focus = false;
        char time_draft[32]{};
        bool fitted = false;
        float fitted_duration = 0;
        double view_start = 0, view_end = 10;
        float scroll = 0;
        float playhead_x = 0;
        int pan_button = -1;
        bool pan_active = false;
        ImVec2 pan_press{};
        double pan_view_start = 0;
        float pan_scroll = 0;
        int pan_hit_kind = 0, pan_hit_index = -1;
        double pan_hit_time = 0;
        int bar_drag = 0;
        bool loop_shown = false;
        float bar_press_x = 0;
        double bar_view_start = 0, bar_view_end = 0;
        // The vertical lane scrollbar (shown only while the lanes overflow):
        // dragging, where on the thumb it grabbed and the scroll before the
        // press (Escape restores it).
        bool vbar_drag = false;
        float vbar_grab = 0, vbar_scroll = 0;
        ImVec4 rects[kAnimRects]{};
        ImVec4 overlap_rect{};
        int autokey_pending = -1;
        bool shortcuts_live = false;
        double autokey_until = -1;
        bool autokey_shown = false;
        int trims_drawn = 0, crossfades_drawn = 0, fx_crossfades_drawn = 0;
        // Stage FX strips: a body drag moves the start (and vertically switches
        // FX tracks), either edge trims the length (drafts commit on release).
        std::uint32_t fx_drag_id = 0;
        float fx_origin_start = 0, fx_origin_length = 0;
        float fx_draft_start = 0, fx_draft_length = 0;
        int fx_origin_track = 0, fx_draft_track = 0;
        bool fx_drop_new_track = false;
        int fx_strips_drawn = 0, fx_lanes_drawn = 0;
        std::vector<std::pair<std::uint32_t, int>> extra_fx_tracks;
        std::uint32_t fx_lane_menu_uid = 0;
        int fx_lane_menu_track = 0;
        bool fx_add_override = false;
        std::uint32_t fx_add_uid = 0;
        int fx_add_track = 0;
        double fx_add_time = -1.0;
        struct AnimSelItem {
            int kind = 0;
            int index = -1;
            std::uint32_t fx_id = 0;
            float origin_start = 0.0f;
            float origin_length = 0.0f;
            bool operator==(const AnimSelItem& other) const noexcept {
                return kind == other.kind && index == other.index;
            }
        };
        std::vector<AnimSelItem> multi_sel;
        std::vector<AnimSelItem> marquee_base;
        bool marquee_active = false;
        bool marquee_additive = false;
        ImVec2 marquee_start{};
        ImVec2 marquee_end{};
        int group_hit_kind = 0;
        int group_hit_index = -1;
        bool group_toggle_on_click = false;
        bool group_shift_added = false;
        double group_delta = 0.0;
        double group_min_delta = 0.0;
        double group_max_delta = 0.0;
        bool drag_snap_active = false;
        double drag_snap_time = 0.0;
        int fx_menu_index = -1;
        std::uint32_t fx_menu_id = 0;
        std::uint32_t fx_menu_sequence = 0;
        float fx_menu_scale = 1, fx_menu_cp1 = 0;
        int fx_menu_track = 0;
        // The FX menu's Offset / Angles drags (anchor-local): the values shown
        // while a drag runs, and whether this gesture already sent a step (the
        // rest of the drag merges into it, so one release is one Undo step).
        float fx_menu_offset[3]{}, fx_menu_angles[3]{};
        bool fx_menu_placing = false;
        bool fx_dock_preview_active = false;
        // Multi-CP animation inspector (DLYFX002, CP0-CP3) inside the FX popup.
        int fx_menu_cp_index = 0;
        bool fx_menu_cp_open = false;
        std::uint32_t fx_menu_cp_sync_cue = 0;
        int fx_menu_cp_sync_idx = -1;
        float fx_menu_cp_value[3]{};
        // Camera cut strips (sel_kind 8): a body drag moves, either edge
        // trims (hover shows the edge grip); drafts commit on release.
        float cut_origin_start = 0, cut_origin_length = 0;
        float cut_draft_start = 0, cut_draft_length = 0;
        float cut_low = 0, cut_high = 0;
        int cut_strips_drawn = 0;
        // Cut blends (DLYTME01): the diamond's draft seconds while dragged,
        // the wedges painted last frame and the first drawn diamond's rect.
        float cut_blend_draft = 0;
        int cut_blend_wedges_drawn = 0;
        ImVec4 cut_blend_handle{};
        bool cuts_lane_shown = false;
        bool camera_menu_open = false;
        bool empty_camera_hint = false;
        bool motion_trails = false;
        bool onion_ghosts = false;
        std::uint32_t obj_menu_uid = 0;
        std::uint32_t obj_rename_uid = 0;
        bool obj_rename_request = false;
        bool obj_rename_focus = false;
        char obj_rename[camera_cuts::kNameBytes]{};
        bool cuts_expanded = false;
        int cut_cards_drawn = 0, cut_thumbs_drawn = 0;
        std::size_t cuts_seen = 0;
        bool wave_open = false, face_bar_open = true;
        float wave_anim = 0.0f, voice_anim = 0.0f, sfx_anim = 0.0f, face_anim = 0.0f,
              drawer_h = 0.0f;
        unsigned bus_clips_seen = 0;
        int bus_drag_clip_id = 0;
        double bus_drag_start = 0.0, bus_drag_origin = 0.0;
        bool bus_drag_moved = false;
        int bus_menu_clip_id = 0;
        char bus_menu_clip_label[32]{};
        bool audio_menu_open = false;
        float audio_gain_draft = 0.0f;
        bool audio_gain_dragging = false;
        bool audio_sync_playing = false;
        double audio_sync_time = 0.0;
        double audio_sync_loop_a = 0.0, audio_sync_loop_b = 0.0;
        bool audio_remote_seen = false;
        std::uint32_t audio_remote_seq = 0;
        ImVec4 audio_button_rect{}, wave_rect{}, voice_rect{}, sfx_rect{}, face_rect{};
        int beat_pins_drawn = 0, marker_flags_drawn = 0, beat_lines_drawn = 0;
        int wave_bars_drawn = 0, face_bars_drawn = 0;
        ImVec4 marker_rects[kAnimMarkerRects]{};
        int marker_drag_index = -1;
        double marker_origin = 0.0, marker_draft = 0.0;
        int marker_pending_index = -1;
        double marker_pending_time = 0.0, marker_pending_until = 0.0;
        std::uint32_t marker_pending_seq = 0;
        int marker_menu_index = -1;
        double marker_menu_time = 0.0;
        bool marker_menu_open = false;
        int marker_rename_index = -1;
        char marker_rename[24]{};
        bool marker_rename_request = false, marker_rename_focus = false;
        bool marker_rename_open = false;
        int marker_labels_drawn = 0;
        float marker_hair_x = -1.0f;
        bool wave_hi_res = false;     // the waveform drew DLYWAV01 bins
        int loop_hover = 0;
        ImVec4 marker_menu_rects[3]{};
        bool replay_sync = true;
        bool replay_sync_playing = false;
        bool replay_sync_saw_running = false;
        double replay_sync_prev_time = 0.0;
        double replay_sync_busy_until = 0.0;
        std::int64_t last_replay_scrub_tick = -1;
        double last_replay_scrub_sent = 0.0;
        double replay_scrub_settle_until = 0.0;
        ImVec4 replay_sync_rect{};
    } anim_;
    struct BlockingDrawn {
        int trail_segments = 0, trail_ticks = 0, ghost_bones = 0;
    } blocking_;
    struct BlockingCache;
    std::shared_ptr<BlockingCache> blocking_cache_;
    int replay_player_filter_ = -1;
public:
    static void roster_label(const EditorRosterEntry& entry, char* out, std::size_t capacity);
private:
    ImFont* panel_font = nullptr;
    ImFont* heading_font = nullptr;
    ImFont* title_font = nullptr;
    float panel_scale = 1.0f;
    bool show_path_guides = true;
    VisualizationGeometry guide_geometry;
    VisualizationFrustum anim_frustum_{};
    double anim_frustum_time_ = 0.0;
    char anim_frustum_tag_[24] = "CAM";
    int spline_drag_node_ = -1;
    bool spline_drag_active_ = false;
    bool spline_drag_rotate_ = false;
    ImVec2 spline_drag_start_mouse_{};
    CameraPose spline_drag_start_pose_{};
    CameraPose spline_drag_live_pose_{};
    bool stage_map_events_paused_ = true;
    bool stage_map_events_pending_value_ = true;
    double stage_map_events_pending_until_ = 0, stage_map_events_retry_ = 0;
    ImVec4 stage_map_events_rect_{};
    ImVec4 exposure_pin_rect_{};
    ImVec4 ambient_particles_rect_{};
    int curve_source_ = 0;
    int curve_target_source_ = 0;
    std::uint32_t curve_target_uid_ = 0;
    double curve_target_until_ = 0.0;
    unsigned curve_sources_mask_ = 1;
    bool curve_normalize_ = false, curve_ease_key_live_ = false, curve_fullscreen_ = false;
    bool curve_scrubbing_ = false, curve_anim_scrubbing_ = false;
    unsigned curve_anim_channel_[2]{0, 0};
    int curve_anim_key_ = -1;
    double curve_anim_key_at_ = -1;
    double curve_anim_range_[2]{0, 1};
    std::uint32_t curve_anim_uid_ = 0;
    struct CurveAnimDrag {
        bool active = false, moved = false;
        int key = -1;
        int axis_lock = 0; // 0 = free (Alt), 1 = value-only, 2 = time-only
        double value = 0, original_value = 0, time = 0, original_time = 0;
        ImVec2 mouse{};
    } curve_anim_drag_;
    struct CurveBezierDrag {
        bool active = false;
        int key = -1, segment = -1, handle = 0, slot = 0;
        float handles[4]{}, original[4]{};
        ImVec2 mouse{};
    } curve_bezier_drag_;
    ImVec2 curve_bezier_points_[3]{};
    struct CurveCameraEaseDrag {
        bool active = false;
        int segment = -1, handle = 0, slot = 0;
        double handles[4]{};
        std::uint32_t original = 0;
    } curve_camera_ease_drag_;
    struct CurveCameraEaseHold {
        bool active = false;
        int segment = -1;
        std::uint32_t word = 0, revision = 0;
        std::uint64_t session = 0;
        double until = 0;
    } curve_camera_ease_hold_;
    ImVec2 curve_camera_handle_points_[3]{};
    std::vector<ImVec2> curve_camera_draft_line_;
    std::uint32_t scene_clipboard_uid_ = 0;
    int gizmo_surface_badge_frame_ = -1;
    struct CurveAnimPending {
        bool active = false;
        bool from_drag = false;
        int kind = 0, key = -1;
        unsigned channel = 0;
        bool face = false;
        std::uint32_t uid = 0, sequence = 0;
        double value = 0, time = 0, original_time = 0, until = 0;
        float handles[4]{};
        int easing = 0;
    } curve_anim_pending_;
    double curve_anim_view_[2]{0, 1};
    bool curve_anim_view_valid_ = false;
    bool curve_anim_view_solo_ = false, curve_anim_view_norm_ = false;
    std::uint32_t curve_anim_view_uid_ = 0;
    std::uint32_t curve_anim_view_seq_ = 0;
    unsigned curve_anim_view_key_ = ~0u;
    double curve_anim_time_view_[2]{0, 10};
    bool curve_anim_time_full_ = true, curve_anim_panning_ = false;
    float curve_anim_pan_mouse_ = 0;
    double curve_anim_pan_start_[2]{};
    ImVec4 curve_fit_rect_{};
    struct CurveCameraPending {
        bool active = false;
        int kind = 0;
        unsigned index = 0, axis = 0, mode = 0;
        std::uint32_t revision = 0;
        std::uint64_t session = 0;
        double value = 0, original = 0, incoming = 0, outgoing = 0, until = 0;
    } curve_camera_pending_;
    std::shared_ptr<const VisualizationPath> curve_last_graph_;
    double curve_last_graph_at_ = -1e30;
    bool curve_showing_last_ = false;
    ImVec4 curve_source_rect_{}, curve_normalize_rect_{}, curve_fullscreen_rect_{},
        curve_ease_auto_rect_{}, curve_ease_rects_[3]{}, curve_group_rects_[4]{};
    ImVec4 curve_anim_plot_rect_{};
    // The Camera graph's Speed group (DLYTME01 keys): the selected key, a
    // key drag's draft (one op 1 send on release) and the test hooks.
    int speed_sel_ = -1;
    int curve_group_next_ = -1;
    struct SpeedDrag {
        int index = -1;
        double time = 0, speed = 1;
        double press_time = 0, press_speed = 1;
        float press_x = 0, press_y = 0;
        bool active = false, moved = false;
    } speed_drag_;
    std::uint32_t speed_seen_keys_ = 0;
    double speed_seen_time_ = 0;
    double speed_pending_time_ = -1;
    int speed_pending_frames_ = 0;
    ImVec4 speed_rects_[6]{};
    std::vector<ImVec2> speed_points_;
    std::vector<ImVec2> curve_anim_points_;
    char curve_value_pill_[64]{};
    void draw_anim_camera_frustum(const EditorSnapshot& state, const VisualizationPath& path);
    float timeline_x0_ = 0, timeline_x1_ = 0, timeline_y_ = 0;
    std::uint64_t timeline_drags_ = 0;
    bool reset_path_confirm_ = false;
    const char* timeline_view_id_ = nullptr;
    float timeline_view_start_ = 0, timeline_view_end_ = 0;
    edit_order::PlaybackScrollState transport_scroll_follow_{};
    edit_order::PlaybackScrollState curve_scroll_follow_{};
    edit_order::PlaybackScrollState curve_anim_scroll_follow_{};
    edit_order::PlaybackScrollState anim_scroll_follow_{};
    std::size_t timeline_fit_count_ = 0;
    double timeline_fit_first_ = 0, timeline_fit_last_ = 0;
    bool timeline_panning_ = false;
    float timeline_pan_anchor_ = 0, timeline_pan_start_ = 0, timeline_pan_end_ = 0;
    int timeline_bar_drag_ = 0;
    float timeline_bar_press_x_ = 0, timeline_bar_start_ = 0, timeline_bar_end_ = 0;
    float timeline_bar_cancel_start_ = 0, timeline_bar_cancel_end_ = 0;
    bool timeline_ruler_scrubbing_ = false;
    float timeline_ruler_scrub_origin_ = 0;
    float curve_scrub_origin_ = 0;
    bool studio_palette_open_ = false;
    bool studio_palette_focus_ = false;
    bool studio_settings_open_ = false;
    bool studio_settings_focus_ = false;
    int escape_handled_frame_ = -1;
    char studio_palette_query_[96]{};
    int studio_palette_cursor_ = 0;
    bool anim_focus_selected_ = false;
    bool anim_whisper_ = false;
    ImVec4 modal_rect_{};
    struct PipUiState {
        bool open = false, guides = true;
        camera_pip::PipSourceKind kind = camera_pip::PipSourceKind::Master;
        std::uint32_t source_id = 0;
        bool placed = false, user_placed = false;
        float x = 0, y = 0, width = 0;
        ImVec4 rect{}, image_rect{};
        ImVec4 controls[8]{};
        bool window_drag = false, resize_drag = false, menu_open = false;
        ImVec2 grab{};
        float grab_width = 0;
        bool aim_active = false;
        ImVec2 aim_last{};
        double live_dpitch = 0, live_dyaw = 0, live_zoom = 1;
        double sent_dpitch = 0, sent_dyaw = 0, sent_zoom = 1;
        bool awaiting = false;
        std::uint32_t await_revision = 0;
        double await_until = 0;
        bool wheel_active = false;
        double wheel_last = -1;
        std::uint32_t wheel_token = 0, next_token = 1;
        std::uint32_t wheel_revision = 0;
        double wheel_clock = 0;
        camera_pip::PipSourceKind wheel_kind = camera_pip::PipSourceKind::Master;
        std::uint32_t wheel_source = 0;
        camera_pip::PipEditResolution edit{};
        camera_pip::PipEditStatus status = camera_pip::PipEditStatus::Unavailable;
        double status_until = 0;
        int edits_sent = 0, jumps_sent = 0;
        bool jumped = false;
        CameraPose swap_pose{};
        bool jump_pending = false;
        CameraPose jump_pose{};
        double jump_lens = 0, jump_until = 0;
        std::uint64_t session = 0;
        bool refresh_requested = false;
        ImTextureID texture = 0;
        unsigned texture_w = 0, texture_h = 0;
        bool mirror = false;
        int burst_state = 0;
        PipFrameRequest request{};
    } pip_;
    bool studio_palette_scroll_ = false;
    void draw_studio_whisper(const EditorSnapshot& state);
    void draw_studio_palette(const EditorSnapshot& state);
    void draw_studio_settings(const EditorSnapshot& state);
    void draw_live_fx_filter(const EditorSnapshot& state, bool locked, bool show_title = true);
    char fx_filter_query_[64]{};
    int fx_filter_category_ = 0;
    int fx_filter_ability_slot_ = 0;
    std::uint64_t fx_hover_blink_hash_ = 0;
    int fx_hover_blink_frame_ = -1;
    ImVec4 fx_filter_well_rect_{};
    void handle_studio_hotkeys(const EditorSnapshot& state);
    // Stage Collab (dolly_collab_ui.cpp): the searchable modal, the peers'
    // camera frustums, name tags and soft-lock badges in the viewport, and
    // the local gizmo drag's soft lock.
    bool studio_collab_open_ = false;
    bool studio_collab_focus_ = false;
    bool studio_collab_scroll_ = false;
    char studio_collab_query_[96]{};
    char studio_collab_code_[25]{};
    int studio_collab_cursor_ = 0;
    int studio_collab_mode_ = 0;
    bool studio_collab_workshop_ = false;
    int studio_collab_view_ = 0;
    char studio_collab_name_[25]{};
    char studio_collab_pass_[25]{};
    bool collab_show_cameras_ = true;
    bool collab_show_tags_ = true;
    bool collab_show_locks_ = true;
    bool collab_mirror_pref_ = true;
    struct CollabTimelineSync {
        bool sent = false, sent_playing = false, sent_loop = false, sent_clean = false;
        double sent_time = 0.0, sent_duration = 0.0, sent_at = -1.0;
        bool mirroring = false;
        std::uint32_t mirror_peer = 0;
        double mirror_time = 0.0, mirror_last = 0.0;
        float net_playhead = -1.0f;
        bool net_playing = false;
        double net_at = 0.0;
        bool external_clock = false;
    } collab_tl_{};
    std::uint32_t collab_drag_uid_ = 0;   // the soft lock this editor holds (0 none)
    CollabDrawn collab_drawn_{};
    CollabDrawn& collab_frame_drawn() noexcept {
        const int frame = ImGui::GetFrameCount();
        if (collab_drawn_.frame != frame) {
            collab_drawn_ = CollabDrawn{};
            collab_drawn_.frame = frame;
        }
        return collab_drawn_;
    }
    void draw_studio_collab(const EditorSnapshot& state);
    void draw_stage_view_tools(const EditorSnapshot& state);
    // pass 0: frustums and soft-lock rings on the background list (under
    // every gizmo); pass 1: the name tags and "Edited by" pills on the scene
    // window, above the gizmo and light helper lines.
    void draw_collab_presence(const EditorSnapshot& state, int pass);
    void update_collab_drag_lock(const EditorSnapshot& state);
    void update_collab_timeline(const EditorSnapshot& state);
    void update_collab_timeline_at(const EditorSnapshot& state, double now);
    void draw_collab_timeline_banner(const ImVec4& dock);
    void draw_collab_followers_banner(const EditorSnapshot& state);
    void draw_studio_collab_settings(const EditorSnapshot& state);
    void draw_replay_lift_modal(const EditorSnapshot& state);
    void draw_stage_bone_picker_popover(const EditorSnapshot& state);
    void abandon_sandbox_gestures(bool camera = true);
    // Sends the release for a held soft lock (when still connected) and
    // forgets it. ImGui-free, so cancel_sandbox_interaction() can call it on
    // frames the viewport never draws.
    void release_collab_drag_lock() noexcept;
    struct ReplayCamDrag {
        bool armed = false, dragging = false;
        int index = -1;
        float origin_x = 0.f;
        double origin_tick = 0.0, draft_tick = 0.0, origin_time = 0.0;
        std::uint32_t revision = 0;
    } replay_cam_drag_{};
    int replay_cam_menu_index_ = -1;
    double replay_cam_menu_time_ = 0.0;
    double replay_cam_menu_tick_ = 0.0;
    std::uint32_t replay_cam_menu_rev_ = 0;
    struct ReplayDofDrag {
        bool armed = false, dragging = false;
        int index = -1;
        float origin_x = 0.f;
        double origin_time = 0.0, draft_time = 0.0;
    } replay_dof_drag_{};
    int replay_dof_menu_index_ = -1;
    double replay_dof_menu_time_ = 0.0;
    ImVec4 capture_prompt_rect_{};
};

bool scene_chord_pressed(SceneKey key, bool loose);
void scene_key_label(SceneKey key, char* out, std::size_t size);
void binding_key_label(EditorBinding binding, char* out, std::size_t size);
void action_key_label(EditorAction action, char* out, std::size_t size);
bool replay_chord_pressed(ReplayKey key);
void replay_key_label(ReplayKey key, char* out, std::size_t size);
}
