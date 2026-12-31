#pragma once
#include "dolly_anim_keys.hpp"
#include "dolly_clip_browse.hpp"
#include "dolly_rail_fields.hpp"
#include "dolly_rig_appearance.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_sandbox_catalog.hpp"
#include "dolly_sound_catalog.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_viewport_pick.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
namespace dolly {

bool sandbox_held_frame(const SceneSandboxConfig& scene, unsigned scene_count,
                        const rig::PoseConfig* poses, std::uint32_t uid,
                        rig::BoneTransform& frame);
bool sandbox_object_world_frame(const SceneSandboxConfig& scene, unsigned scene_count,
                                const rig::PoseConfig* poses, std::uint32_t uid,
                                rig::BoneTransform& frame);
struct SandboxGizmoDrag {
    bool active = false;
    bool moved_3px = false;
    int mode = 0;
    int axis = -1;
    // Scrub keys held (scrub::Mods::bits): Ctrl fine 0.2x, Shift fast 2.5x, Alt
    // snap (16 u move, 15 deg rotate, 0.25x scale). A change re-anchors `base`.
    unsigned mods = 0;
    std::uint32_t uid = 0;
    double live[7] = {0, 0, 0, 0, 0, 0, 1};
    ImVec2 base_mouse{};
    double base[7] = {0, 0, 0, 0, 0, 0, 1};
    double start[7] = {0, 0, 0, 0, 0, 0, 1};
    // The engine pose keeps following `live` after the mouse release until the
    // published block reflects the commit (or `override_until` passes), so a
    // commit never snaps back for a frame. `override_seq` is the publication
    // sequence the commit was based on: any newer block ends the hold at once.
    bool override_active = false;
    double override_until = -1;
    double override_pose[7] = {0, 0, 0, 0, 0, 0, 1};
    std::uint32_t override_seq = 0;
    // Blender-style modal transform (G / R / S in the viewport): no button is
    // held; the pointer drives `live` until a left click / Enter commits one
    // SceneSandboxTransform or a right click / Escape restores `start`.
    // `axis` is the X / Y / Z lock (-1 free). `start_mouse` is the pointer at
    // the key press; an axis change re-anchors from it and `start`.
    bool modal = false;
    ImVec2 start_mouse{};
    double turn = 0;
    double prev_angle = 0;
    double start_distance = 0;
    bool trackball = false;
    double trackball_q[4] = {1, 0, 0, 0};
    ImVec2 trackball_mouse{};
    bool surface_snap = false;
    bool surface_hit = false;
    int surface_source = -1;
    double surface_point[3]{};
    int hud_frame = -1;
    int guide_frame = -1;
    ImVec4 hud_rect{};
};
struct SandboxUiState {
    // Left Scene drawer: 0 Weather, 1 Library, 2 Scene. `published_active` is
    // the last DLYSCN01 flag bit 0 seen, so the desktop's mode switch reaches
    // the drawer without a feedback loop.
    int page = 0;
    bool published_active = false;
    bool mode_request_pending = false;
    double mode_request_until = 0;
    int mode_request = 0;
    int source = 0;
    sandbox_catalog::Filter filter = sandbox_catalog::Filter::All;
    sandbox_catalog::CharFilter char_filter = sandbox_catalog::CharFilter::Heroes;
    char search[64]{};
    struct SoundBrowserState {
        sound_catalog::Catalog catalog;
        int tab = 0;
        int hero_idx = 0;
        int selected_hero_group = -1;
        int selected_partner_group = -1;
        int selected_convo = -1;
        char search[64]{};
        bool scan_requested = false;
        double last_poll = 0.0;
        std::string filter_key;
        std::vector<int> filtered_convos;
        std::vector<int> filtered_rows;
    } sound;
    int tool = 0;
    bool ground = true;
    bool snap_grid = true;
    bool snap_angle = true;
    bool drag_active = false;
    int drag_kind = 0;
    std::uint32_t drag_id = 0;
    char drag_name[64]{};
    char drag_model[256]{};
    bool drag_is_character = false;
    float drag_yaw = 0.0f;
    bool drag_preview_live = false;
    int drag_light_helper_frame = -1;
    double place_distance = 600.0;
    bool drag_distance_override = false;
    bool prewarm_sent = false;
    unsigned selected = ~0u;
    bool select_pending = false;
    double select_pending_until = 0;
    std::uint32_t select_pending_seq = 0;
    std::uint32_t mirror_uid = 0;
    bool light_aim = false;
    double pose[7] = {0, 0, 0, 0, 0, 0, 1};
    bool pose_editing = false;
    double pose_pending_until = -1;
    double pose_sent_at = 0;
    double cone_sent_at = 0;
    double color[3] = {1, .85, .65};
    bool color_editing = false;
    double color_pending_until = -1;
    std::vector<std::uint32_t> visible;
    std::string visible_key;
    std::uint64_t visible_generation = ~std::uint64_t(0);
    sandbox_catalog::Cache catalog_cache;
    SandboxGizmoDrag gizmo;
    std::uint64_t multi_select_mask = 0;
    int group_pivot_mode = 0;
    bool drop_to_surface_req = false;
    bool drop_hide_active = false;
    int drop_wait_frames = 0;
    int hover_axis = -1;
    ImVec2 axis_tips[3]{};
    unsigned axis_tips_shown = 0;
    ImVec4 header_rects[2]{};
    ImVec4 shadow_rects[2]{};
    bool clear_confirm = false;
    double clear_confirm_until = -1;
    int drop_source = 0;
    int drop_pill_frame = -1;
    bool drop_pill_foreground = false;
    double last_probe_serial = 0;
    bool quick_open[4]{};
    int rig_page = 0;
    // Rig drawer rects last drawn (tests): 0..2 the Pose / Clips / Cloth
    // tabs, 3 the header (i), 4 the Cloth page (i), 5 its last slider, 6..10
    // the Pose page section headers (Quick pose, Hands, Face, Extras,
    // Selected bone; empty when not offered), 11 the last hands / face /
    // extras slider, 12 the Face (i), 13 the last hand preset button, 14 the
    // Limb IK header (empty when the character has no chains), 15 the row
    // of limb pills, 16 Pin feet, 17 the Pelvis height slider, 18 the Limb IK
    // (i), 19 the selected limb's Elbow / Knee roll slider, 20 the Limb IK
    // section Reset, 21 the Appearance header (empty when not offered), 22
    // the first bodygroup control, 23 the bodygroups Reset, 24 the first
    // hero prop button, 25 the bodygroups (i), 26 the Cloth page Tail physics
    // toggle (empty without a tail), 27 the Cloth page key diamond, 28..33 the
    // Pose page section key diamonds (Quick pose, Hands, Face, Extras, Selected
    // bone, Limb IK; empty when not drawn), 34 the Pose page Mirror button,
    // 35 its Poses (Pose Library) button, 36 / 37 the Limb IK legs Limit /
    // Stretch toggle (empty without both legs).
    ImVec4 rig_rects[39]{};
    ImVec4 key_rects[4]{};
    int pose_section = 4;
    int hand_side = 1;
    // Hands, face and extras shown while an edit travels to the editor (a
    // slider drag, a preset, a toggle), held until the DLYRIG01 publication
    // agrees or `until` passes; `sent_at` throttles live drags.
    struct DetailEdit {
        std::uint32_t uid = 0;
        std::array<std::int8_t, rig::kDetailCount> value{};
        bool dragging = false;
        int drag_frame = -1;
        double until = -1;
        double sent_at = -1;
    } detail_edit;
    // Cloth page: the settings shown while an edit travels to the editor
    // (a slider drag, a toggle), held until the DLYRIG01 publication agrees
    // or `until` passes. `sent_at` throttles the live drag updates.
    struct ClothEdit {
        std::uint32_t uid = 0;
        rig::ClothSettings value{};
        bool dragging = false;
        int drag_frame = -1;
        double until = -1;
        double sent_at = -1;
    } cloth_edit;
    struct AppearanceEdit {
        std::uint32_t uid = 0;
        std::string model;
        std::vector<std::string> names;
        std::vector<rig::Bodygroup> bodies;
        std::vector<std::size_t> props;
        std::uint64_t mask = 0;
        double mask_until = -1;
        int prop = -1;
        bool prop_held = false;
        double prop_until = -1;
    } appearance;
    // Limb IK: the limb the pills and the viewport diamonds select (rig::Limb,
    // -1 none), and the IK block shown while an edit travels to the editor
    // (a pill, a field, a slider drag, a diamond drag), held until the
    // DLYRIG01 publication agrees or `until` passes.
    int ik_limb = -1;
    // Rig drawer Reset: the pose edits show as reset from the click until the
    // DLYRIG01 publication moves past `seq` (or `until` passes), so no slider,
    // count or section shows a stale edit while the reset travels.
    std::uint32_t rig_reset_uid = 0;
    std::uint32_t rig_reset_seq = 0;
    std::uint32_t rig_reset_anim_seq = 0;
    bool rig_reset_had_poses = false;
    double rig_reset_until = -1;
    struct IkEdit {
        std::uint32_t uid = 0;
        rig::LimbIk value{};
        bool dragging = false;
        int drag_frame = -1;
        double until = -1;
        double sent_at = -1;
    } ik_edit;
    int ik_hover = -1;
    int ik_hover_axis = -1;
    int ik_pole_hover = -1;
    // A diamond drag: the runtime solves `live` every frame through its IK
    // drag override; one SceneSandboxRigIk (or SceneSandboxRigIkSpace for pole)
    // is sent on release (Esc restores `start` and sends nothing).
    struct IkGesture {
        bool active = false;
        bool moved_3px = false;
        bool pole_mode = false;
        int limb = -1;
        int axis = -1;
        std::uint32_t uid = 0;
        unsigned mods = 0;
        float roll = 0.0f;
        float start[3]{};
        float base[3]{};
        float live[3]{};
        ImVec2 base_mouse{};
        bool override_active = false;
        double override_until = -1;
        std::uint32_t override_seq = 0;
    } ik_drag;
    bool rig_show_face_pins = false;
    bool rig_face_pins_auto_suppressed = false;
    bool rig_face_pins_mirror = false;
    bool rig_face_finetune_open = false;
    int face_pin_hover = -1;
    struct FacePinGesture {
        bool active = false;
        bool moved_3px = false;
        int pin = -1;
        std::uint32_t uid = 0;
        bool x_mirror = false;
        std::array<std::int8_t, rig::kDetailCount> start_details{};
        std::array<std::int8_t, rig::kDetailCount> live_details{};
        ImVec2 base_mouse{};
        float head_left_px[2]{};
        float head_up_px[2]{};
        float eye_span_px = 64.0f;
        char readout[64]{};
        bool override_active = false;
        double override_until = -1;
        std::uint32_t override_seq = 0;
    } face_pin_drag;
    int ring_hover = -1;
    // A rotate-ring drag on the picked bone. The engine follows `live` every
    // frame through the runtime bone override; one SceneSandboxRigBone is sent
    // on release (Esc restores `start` and sends nothing). Like the gizmo, the
    // override is held after the release until the DLYRIG01 publication
    // reflects the commit (or `override_until` passes).
    struct RingGesture {
        bool active = false;
        bool moved_3px = false;
        ImVec2 base_mouse{};
        int ring = -1;
        std::uint32_t uid = 0;
        std::uint32_t key = 0;
        unsigned mods = 0;
        float start[3]{};
        float base[3]{};
        float live[3]{};
        bool sent = false;
        float sent_angles[3]{};
        rig::RingDrag math{};
        bool override_active = false;
        double override_until = -1;
        std::uint32_t override_seq = 0;
    } ring;
    // Blender-style modal bone transform on the picked bone (no button held):
    // R turns it (kind 0) through the runtime bone override; G moves its IK
    // limb target (kind 1) or the pelvis height (kind 2) through the IK drag
    // override. A left click / Enter sends one SceneSandboxRigBone or
    // SceneSandboxRigIk; a right click / Escape restores `start` and sends
    // nothing. `axis` is the X / Y / Z lock (-1 free: rotate turns about
    // `auto_axis`, the ring that faces the camera most; move drags in the
    // view plane).
    struct BoneModal {
        bool active = false;
        int kind = 0;
        std::uint32_t uid = 0;
        std::uint32_t key = 0;
        int bone = -1;
        int limb = 0;
        int axis = -1;
        int auto_axis = 1;
        unsigned mods = 0;
        float roll = 0.0f;
        float start[3]{};
        float base[3]{};
        float live[3]{};
        float axes[3][3]{};
        ImVec2 start_mouse{};
        ImVec2 base_mouse{};
        double turn = 0;
        double prev_angle = 0;
        char name[64]{};
        // The pelvis commit is held like the ring and IK ones until DLYRIG01
        // reflects it (bounded to .35 s).
        bool pelvis_hold = false;
        std::uint32_t pelvis_uid = 0;
        double pelvis_until = -1;
        std::uint32_t pelvis_seq = 0;
        float pelvis_z = 0.0f;
        char hint[128]{};
        double hint_until = -1;
        int hud_frame = -1;
        int guide_frame = -1;
        ImVec4 hud_rect{};
    } bone_modal;
    std::uint32_t rig_bone_viewport_uid = 0;
    struct Orbit {
        bool active = false;
        bool pending = false;
        bool handoff_sent = false;
        bool pan = false;
        double pivot[3]{};
        ImVec2 last{};
    } orbit;
    struct Fly {
        bool active = false;
        bool pending = false;
        bool handoff_sent = false;
        ImVec2 last{};
        double speed = 1.0;
        int steps = 0;
        // Shift + Scroll Dolly Zoom: the subject distance locked on the first
        // notch (center depth, the selection, else the drawer's distance) and
        // tracked across notches with the lens zoom; W A S D movement or the
        // right button's release unlocks it. `dz_probe`: this flight owns the
        // center-screen depth probe, kept warm for the whole flight so the
        // first notch finds the depth ready; `dz_probe_since` is the serial of
        // its first center request (only samples answering it or a later one
        // are used, never another feature's pointer probe). `dz_refine`: the
        // first notch locked before the center sample arrived (on the
        // selection or the fallback), so the sample re-projects the subject
        // once when it lands after `dz_refine_after`, within
        // kDollyZoomRefineFrames frames.
        bool dz_locked = false;
        bool dz_probe = false;
        std::uint64_t dz_probe_since = 0;
        bool dz_refine = false;
        std::uint64_t dz_refine_after = 0;
        int dz_refine_frames = 0;
        double dz_distance = 300.0;
        double dz_zoom = 1.0;
        int dz_steps = 0;
    } fly;
    ImVec4 favorite_rect{};
    std::uint32_t favorite_id = ~0u;
    bool placement_open = false;
    bool beam_open = false;
    bool transform_open = false;
    bool plume_aim_open = false;
    bool fog_aim_open = false;
    bool constraints_open = false;
    int constraint_kind = 0;
    int constraint_target_idx = 0;
    int constraint_anchor = 5;
    bool constraint_maintain = true;
    double constraint_handoff_s = 0.0;
    std::uint32_t constraint_bone_key = 0;
    char constraint_bone_name[64]{};
    int stage_bone_cam_hero_idx = 0;
    int stage_bone_cam_point = 0;
    double stage_bone_cam_duration = 3.0;
    bool stage_bone_cam_lock_aim = false;
    float stage_bone_cam_offsets[6]{-95.0f, 0.0f, 12.0f, 0.0f, 0.0f, 0.0f};
    std::uint32_t stage_cam_bone_uid = 0;
    std::uint32_t stage_cam_bone_key = 0;
    char stage_cam_bone_name[64]{};
    enum class BonePickerMode : int {
        None = 0,
        RigPose = 1,
        PropAttach = 2,
        ConstraintAnchor = 3,
        StageBoneCamera = 4,
        IkSpaceBone = 5,
    };
    struct StageBonePicker {
        BonePickerMode mode = BonePickerMode::None;
        std::uint32_t target_uid = 0;
        unsigned target_scene_idx = 0;
        unsigned slave_scene_idx = 0;
        int ik_limb = 0;
        bool ik_for_pole = false;
        bool keep_world = true;
        char search[64]{};
        bool common_only = true;
        int region = -1;
        std::uint32_t hovered_key = 0;
        std::uint32_t viewport_picked_key = 0;
        char viewport_picked_name[64]{};
        ImVec2 anchor_screen{};
        int opened_frame = -1;
        bool open() const noexcept { return mode != BonePickerMode::None && target_uid != 0; }
        void close() noexcept {
            mode = BonePickerMode::None;
            target_uid = 0;
            hovered_key = 0;
            viewport_picked_key = 0;
            viewport_picked_name[0] = '\0';
        }
    } bone_picker;
    bool hero_take_opts_open = false;
    int hero_take_bake_mode = 0; // 0 = Full body 30 Hz (DLYDNS01), 1 = Editable pose keys
    bool hero_take_capture_vfx = true;
    bool ragdoll_open = false;
    int ragdoll_preset = 0;
    double ragdoll_strength = 260.0;
    unsigned swap_index = ~0u;
    std::uint32_t swap_uid = 0;
    std::uint32_t pilot_light_uid = 0;
    unsigned pilot_light_index = ~0u;
    float pilot_light_scale = 1.0f;
    double camera_position[3]{};
    // Prop inspector Attachment: the disclosure, the Any bone search text and
    // whether a retarget keeps the prop's world pose (else it snaps onto the
    // new bone with a zero offset).
    bool attach_open = false;
    bool attach_keep_world = true;
    bool attach_bone_browse = false;
    char attach_bone_search[48]{};
    // Character inspector Props & weapons: the character's own signature
    // props (rig::hero_props_for, rebuilt only when the row's model changes),
    // the Give Prop / Weapon popup's search text, and the toggle shown while a
    // click travels to the editor (action 179).
    struct HeroPropEdit {
        std::uint32_t uid = 0;
        std::string model;
        std::vector<std::size_t> signature;
        int prop = -1;
        bool held = false;
        double until = -1;
        char search[48]{};
    } hero_prop;
    int rig_region = int(rig::Region::Count);
    std::uint32_t rig_bone_key = 0;
    bool rig_show_bone = true;
    bool rig_drawer_seen = false;
    int rig_hover_bone = -1;
    // Optimistic Idle / Bind base until the DLYRIG01 publication reflects it.
    int rig_preset_pending = -1;
    std::uint32_t rig_preset_uid = 0;
    double rig_preset_until = -1;
    double rig_bone_sent_at = 0;
    // Throttle for the live HSV popup edits, which otherwise commit per frame.
    // `color_dirty` keeps the final colour of a drag pending so its release is
    // never dropped by the throttle.
    double color_commit_at = 0;
    bool color_dirty = false;
    struct CustomMeshEntryUi {
        std::uint32_t idx = 0;
        std::string name;
        std::string path;
        std::string thumb_rel;
        std::uint32_t verts = 0;
        std::uint32_t tris = 0;
    };
    struct CustomMeshUiState {
        std::vector<CustomMeshEntryUi> rows;
        double last_poll = 0.0;
        std::uint64_t idx_mtime = 0;
        std::uint64_t idx_size = 0;
        bool idx_loaded = false;
        std::uint32_t edit_uid = 0;
        char text3d_buf[176]{};
        double text3d_pending_until = -1.0;
        double emissive_color[3] = {1.0, 1.0, 1.0};
        bool emissive_dirty = false;
        bool emissive_editing = false;
        double emissive_commit_at = 0.0;
        double emissive_pending_until = -1.0;
    } custom_mesh;
    struct Clips {
        char search[96]{};
        int category = 0;
        bool shared = false;
        std::shared_ptr<const scene_sandbox_runtime::ClipCatalog> catalog;
        std::vector<std::uint32_t> visible;
        std::string visible_key;
        const void* visible_catalog = nullptr;
        unsigned visible_favorites = ~0u;
        int counts[2 + scene_sandbox_runtime::kClipCategoryCount]{};
        std::vector<std::string> category_labels;
        int cursor = -1;
        bool keyboard = false;
        bool scroll_to_cursor = false;
        std::uint32_t hover_id = 0;
        double hover_since = 0;
        std::uint32_t preview_uid = 0, preview_id = 0;
        float preview_time = -1;
        int list_frame = -1;
        std::set<std::uint32_t> favorites;
        std::string favorites_dir;
        unsigned favorites_revision = 0;
        // Optimistic apply until the DLYRIG01 publication shows the clip.
        std::uint32_t pending_uid = 0, pending_id = 0;
        double pending_until = -1;
        bool scrubbing = false;
        float scrub_time = 0;
        double scrub_until = -1;
        std::uint32_t scrub_uid = 0, scrub_id = 0;
        std::uint32_t name_id = 0;
        std::string name;
        struct Freeze {
            std::uint32_t uid = 0;
            unsigned index = 0;
            bool waiting = false;
            double deadline = -1;
            std::vector<rig::BoneOverride> bones;
            std::size_t next = 0;
            bool streaming = false;
            std::uint32_t token = 0;
        } freeze;
        ImVec4 first_row_rect{}, first_star_rect{}, list_rect{}, chain_rect{};
    } clips;
    struct ClipPopup {
        bool open = false;
        std::uint32_t uid = 0;
        bool from_dock = false;
        bool placed = false;
        float placed_scale = 0;
        float x = 0, y = 0, w = 0, h = 0;
        bool preview_open = false;
        float preview_shift = 0;
        int gesture = 0;
        bool shared = false;
        bool favorites = false;
        int category = 0;
        int badge = 0;
        char search[96]{};
        std::shared_ptr<const scene_sandbox_runtime::ClipCatalog> catalog;
        std::string all_model;
        std::size_t all_count = 0;
        clip_browse::Filtered filtered;
        std::string filter_key;
        const void* filter_catalog = nullptr;
        unsigned filter_favorites = ~0u;
        int cursor = -1;
        std::uint32_t selected = 0;
        bool scroll_to_cursor = false;
        std::uint32_t hover_id = 0;
        double hover_since = 0;
        std::uint32_t focus = 0;
        int focus_source = 0;
        bool freeze_sent = false;
        // Preview playback: an unwrapped clock (the sampler wraps a loop and
        // accumulates root motion), Play / Pause, Loop, In place, Speed.
        double clock = 0;
        bool playing = true;
        bool loop = true;
        bool in_place = true;
        bool tie_motion_user_override = false;
        std::uint32_t tie_motion_auto_id = 0;
        float speed = 1.0f;
        bool scrubbing = false;
        clip_browse::Orbit orbit;
        clip_browse::StickRig stick;
        const void* stick_info = nullptr;
        std::uint32_t stick_uid = 0;
        float radius = 0;
        float height = 0;
        scene_sandbox_runtime::ClipPose pose;
        std::uint32_t pose_id = 0;
        int pose_state = -1;
        clip_browse::Projected projected;
        double sample_ms = 0;
        std::uint32_t preview_uid = 0, preview_id = 0;
        float preview_time = -1;
        int preview_in_place = -1;
        int frame = -1;
        // When the popup's own Escape closed it: the editor's Escape that
        // follows must not also close the drawers.
        double escape_at = -1;
        ImVec4 rect{}, title_rect{}, close_rect{}, list_rect{}, first_row_rect{},
            first_star_rect{}, canvas_rect{}, search_rect{}, resize_rect{}, chain_rect{},
            preview_rect{}, deck_rect{};
        ImVec4 scope_rect[2]{}, favorites_rect{}, category_rect[clip_browse::kCategoryFacets]{},
            badge_rect[clip_browse::kBadgeFacets]{};
    } clip_popup;

    struct FxBrowser {
        bool open = false;
        bool placed = false;
        float x = 0, y = 0, w = 0, h = 0, placed_scale = 0;
        int opened_frame = -1;
        char query[64]{};
        int filter = 0;
        std::string dir;
        sandbox_catalog::particles::ParticleCache cache;
        std::vector<std::uint32_t> rows;
        std::string rows_query;
        int rows_filter = -1;
        std::uint64_t rows_generation = ~std::uint64_t(0);
        bool scroll_reset = false;
        bool preview_active = false;
        struct PendingFavorite {
            std::uint32_t id = 0;
            bool favorite = false;
            double until = 0;
        };
        std::vector<PendingFavorite> pending_favorites;
        double pending_poll_at = 0;
        ImVec4 rect{}, close_rect{}, search_rect{}, list_rect{}, first_row_rect{};
        ImVec4 first_star_rect{};
        ImVec4 filter_rect[sandbox_catalog::particles::kFilterCount]{};
    } fx_browser;

    float chain_blend = 0.15f;
    float gizmo_scale = 1.0f;
    float bone_dot_scale = 1.0f;
    bool gizmo_constant_screen = false;
    bool rig_shape_controls = false;
    std::string viewport_settings_dir;
    bool pose_section_scroll_reset = false;

    static constexpr std::uint32_t kEditableFlagMask =
        scene_sandbox::kRowVisible | scene_sandbox::kRowShadows |
        scene_sandbox::kRowPlayers | scene_sandbox::kRowVolumetricFog;
    std::uint32_t flags_pending_uid = 0;
    std::uint32_t flags_pending_word = 0;
    double flags_pending_until = 0.0;

    std::uint32_t effective_flags(const scene_sandbox::Item& item, double now) noexcept {
        if (flags_pending_uid == item.uid) {
            if (now >= flags_pending_until ||
                ((item.flags & kEditableFlagMask) == (flags_pending_word & kEditableFlagMask))) {
                flags_pending_uid = 0;
                flags_pending_until = 0.0;
            } else {
                return (item.flags & ~kEditableFlagMask) |
                       (flags_pending_word & kEditableFlagMask);
            }
        }
        return item.flags;
    }
    void set_pending_flags(std::uint32_t uid, std::uint32_t word, double now) noexcept {
        flags_pending_uid = uid;
        flags_pending_word = word;
        flags_pending_until = now + 0.8;
    }

    ViewportPickSession viewport_pick;

    struct MapGizmoState {
        bool active = false;
        bool modal = false;
        bool moved_3px = false;
        int mode = 0; // 0 = Move, 1 = Rotate, 2 = Scale
        int axis = -1;
        int hover_axis = -1;
        unsigned mods = 0;
        std::uint32_t uid = 0;
        std::uint64_t piece_key = 0;
        double start[7]{0, 0, 0, 0, 0, 0, 1};
        double base[7]{0, 0, 0, 0, 0, 0, 1};
        double live[7]{0, 0, 0, 0, 0, 0, 1};
        ImVec2 base_mouse{};
        ImVec2 start_mouse{};
        double turn = 0.0;
        double prev_angle = 0.0;
        double start_distance = 0.0;
        bool hover_valid = false;
        std::uint64_t hover_key = 0;
        float hover_mins[3]{};
        float hover_maxs[3]{};
        float hover_orig_pos[3]{};
        float hover_orig_size[3]{};
    } map_gizmo;

    bool busy() const noexcept {
        return drag_active || gizmo.active || ring.active || ik_drag.active ||
               face_pin_drag.active || fly.active || bone_modal.active || viewport_pick.active() ||
               map_gizmo.active;
    }
};
template <class Edit>
inline void mark_drag(Edit& edit, bool active) {
    edit.dragging = active;
    edit.drag_frame = ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : -1;
}
template <class Edit>
inline void settle_stale_drag(Edit& edit) {
    if (edit.dragging &&
        (!ImGui::GetCurrentContext() || ImGui::GetFrameCount() - edit.drag_frame > 1))
        edit.dragging = false;
}
inline void clear_drawer_drags(SandboxUiState& sandbox) {
    sandbox.detail_edit.dragging = false;
    sandbox.cloth_edit.dragging = false;
    sandbox.ik_edit.dragging = false;
}
// The pose the Rig drawer and 3D viewport show for `uid`: the Anim-keyed pose
// when it has pose keys, else DLYRIG01, masked by an in-flight Reset until
// the editor publishes the cleared pose (or `rig_reset_until` passes).
inline const rig::Pose* rig_shown_pose(SandboxUiState& sandbox, std::uint32_t uid,
                                       const rig::PoseConfig* rig_poses, double now,
                                       rig::Pose& storage) {
    const rig::Pose* pose =
        anim_shown_pose(uid, rig_poses ? rig_poses->find(uid) : nullptr, storage);
    if (sandbox.rig_reset_uid == uid) {
        const std::uint32_t rig_seq = rig_poses ? rig_poses->sequence : 0u;
        const auto timeline = editor_scene_anim_snapshot();
        const std::uint32_t anim_seq = timeline ? timeline->sequence : 0u;
        const bool waiting_pub =
            rig_seq == sandbox.rig_reset_seq ||
            (sandbox.rig_reset_had_poses && anim_seq == sandbox.rig_reset_anim_seq);
        if (now < sandbox.rig_reset_until && waiting_pub) {
            if (pose) {
                rig::Pose cleared{};
                cleared.preset = pose->preset;
                cleared.cloth = pose->cloth;
                cleared.mesh = pose->mesh;
                cleared.attach = pose->attach;
                storage = std::move(cleared);
                return &storage;
            }
            return nullptr;
        }
        sandbox.rig_reset_uid = 0;
        sandbox.rig_reset_until = -1;
        sandbox.rig_reset_had_poses = false;
    }
    return pose;
}
inline rig::LimbIk& ik_shown(SandboxUiState& sandbox, std::uint32_t uid, const rig::Pose* pose,
                             double now) {
    auto& edit = sandbox.ik_edit;
    settle_stale_drag(edit);
    const rig::LimbIk published = pose ? pose->ik : rig::LimbIk{};
    if (edit.uid != uid) {
        edit = {};
        edit.uid = uid;
        edit.value = published;
        sandbox.ik_limb = -1;
    } else if (!edit.dragging && !sandbox.ik_drag.active &&
               (now >= edit.until || edit.value.same(published))) {
        edit.value = published;
        edit.until = -1;
    }
    return edit.value;
}
// Kara Replay Bar v5 customisable parts (bit positions in RailDesignState::bar_hidden_mask).
enum RailBarPart : unsigned {
    kPartSearch = 0,
    kPartCollab = 1,
    kPartOutliner = 2,
    kPartCams = 3,
    kPartKills = 4,
    kPartFights = 5,
    kPartSide = 6,
    kPartPreview = 7,
    kPartPlayer = 8,
    kPartCamera = 9,
    kPartSeek = 10,
    kPartPauseAfter = 11,
    kPartSpeed = 12,
    kPartFov = 13,
    kPartCine = 14,
    kPartReadout = 15,
    kPartMarks = 16,
    kPartEdit = 17,
    kPartLift = 18,
    kPartResume = 19,
    kPartVTools = 20,
    kPartVNav = 21,
    kPartVBall = 22,
    kPartAnimAdd = 23,
    kPartAnimRec = 24,
    kPartAnimTools = 25,
    kPartAnimBlend = 26,
    kPartAnimOverlays = 27,
    kPartCurveSource = 28,
    kPartCurveNorm = 29,
    kPartCurveFit = 30,
    kPartCurveEase = 31,
    kPartCurveUndo = 32,
    kPartDrawerBase = 33,
    kPartCount = 49
};

inline bool rail_part_visible(std::uint64_t mask, unsigned part) noexcept {
    return part >= kPartCount ? true : ((mask & (std::uint64_t(1) << part)) == 0u);
}

struct RailDesignState {
    rail_kit::Context kit;
    struct Number {
        double value = 0, published = 0;
        bool active = false;
        bool scene_owned = false;
        bool streaming = false;
        double pending_until = 0;
        double sent_at = 0;
    };
    std::map<ImGuiID, Number> numbers;
    bool rotation = false, visibility = false, death_aim = false, overrides = false, encoder = false,
         hdr_aovs = false;
    bool viewport_guides = false, cinematography = false, camera_rig = false;
    int camera_rig_type = 0;
    int camera_rig_ease = 1;
    double camera_rig_duration = 4.0, camera_rig_radius = 220.0;
    double camera_rig_sweep = 360.0, camera_rig_lift = 0.0;
    int camera_rig_samples = 24;
    std::uint32_t guide_opacity = 75;
    bool weather_timing = false, weather_haze = false, lens_detail = false;
    bool post_fx = false, post_fx_halation_more = false, post_fx_flare_more = false;
    bool cam_guard_open = false, cam_mods_open = false, cam_cut_attach_open = false;
    bool cam_more_open = false, look_more_open = false, look_exp_open = false;
    bool shader_curves_open = false;
    bool optical_dof_open = false;
    bool pov_smooth_open = false;
    bool pov_smooth_fine_open = false;
    bool proj_follow_open = false;
    bool proj_tuning_open = false;
    bool proj_ads_open = false;
    bool shake_components_open = false;
    bool anim_mod_path_open = false;
    int cam_tab = 0;     // 0=Shot, 1=Shake, 2=Motion, 3=Guides
    int follow_tab = 0;  // 0=HUD, 1=Smooth, 2=Projectiles, 3=Offset
    int shake_knock_kind = 0;
    int map_piece_tool = 0;
    std::uint32_t anim_mod_hero_uid = 0;
    char anim_mod_donor[192]{};
    struct ActorLookUiState {
        std::uint32_t last_uid = 0xFFFFFFFFu;
        double tint[3] = {1.0, 1.0, 1.0};
        bool tint_dirty = false;
        double tint_hold_until = -1.0, tint_commit_at = 0.0;
        double emissive[3] = {1.0, 1.0, 1.0};
        bool emissive_dirty = false;
        double emissive_hold_until = -1.0, emissive_commit_at = 0.0;
        double rim[3] = {0.4, 0.8, 1.0};
        bool rim_dirty = false;
        double rim_hold_until = -1.0, rim_commit_at = 0.0;
        double shadow[3] = {0.18, 0.20, 0.32};
        bool shadow_dirty = false;
        double shadow_hold_until = -1.0, shadow_commit_at = 0.0;
        bool fine_open = false;
    } actor_look_stage, actor_look_replay;
    struct DxrSunUiState {
        double sun_color[3] = {1.00, 0.84, 0.62};
        bool sun_dirty = false;
        double sun_hold_until = -1.0, sun_commit_at = 0.0;
        double shadow_tint[3] = {0.26, 0.34, 0.52};
        bool shadow_dirty = false;
        double shadow_hold_until = -1.0, shadow_commit_at = 0.0;
    } dxr_sun_ui;
    bool test_killfeed_preview = false;
    int test_section_hover = -1;

    // Kara Section Customization (overlay/js/layout.js + overlay/css/overlay.css):
    // First-class draggable, collapsible, pop-out floating, hideable drawer sections
    // with independent Replay (top rail, mode 0) and Stage (side rails, mode 1) layouts.
    enum class KaraSection : std::uint8_t {
        CamShot = 0,
        CamFree,
        FollowPlayer,
        FollowRig,
        BoneCamera,
        BoneFrame,
        LookCitadel,
        LookOpticalDof,
        LookLensGrain,
        LookParticles,
        LookScene,
        LookColorFilm,
        LookDebug,
        ExportStills,
        ExportCapture,
        ExportSource,
        ExportLayers,
        SceneObjects,
        SceneInspector,
        LibraryAssets,
        WeatherMain,
        WeatherWind,
        WeatherPrecip,
        WeatherFog,
        WeatherSky,
        WeatherGround,
        WeatherLens,
        WeatherParticles,
        FxPreview,
        FxFilter,
        RigQuick,
        RigIk,
        RigHands,
        RigFace,
        RigExtras,
        RigAppearance,
        RigBone,
        SettingsGizmos,
        ExportFilm,
        ExportQueue,
        MapPieces,
        MapLamps,
        ExportAnimMod,
        RigShader,
        LookHeroShader,
        MapSun,
        Count
    };
    static constexpr std::size_t kKaraSectionCount =
        static_cast<std::size_t>(KaraSection::Count);
    struct SectionMeta {
        const char* id;
        const char* title;
        std::uint8_t home_tab;
        std::uint8_t home_col;
        int home_order;
        bool default_collapsed;
        bool legacy_default_collapsed;
        std::uint8_t mode_mask; // bit 0 = Replay/Camera top rail, bit 1 = Stage side rails
    };
    static constexpr SectionMeta kSectionMeta[kKaraSectionCount] = {
        {"cam.shot",              "Camera",            0,  0, 0, false, false, 1u},
        {"cam.free",              "Free camera",       0,  0, 1, true,  true,  0u},
        {"follow.player",         "Follow a player",   1,  0, 0, false, false, 1u},
        {"follow.rig",            "Follow offset",     1,  0, 1, true,  true,  0u},
        {"bone.camera",           "Bone camera",       2,  0, 0, true,  false, 1u},
        {"bone.frame",            "Frame the camera",  2,  0, 1, true,  false, 1u},
        {"look.citadel",          "Citadel DOF",       3,  0, 0, true,  false, 1u},
        {"look.optical_dof",      "Optical DOF (HDR)", 3,  0, 1, true,  true,  1u},
        {"look.lens_grain",       "Lens & grain",      3,  0, 2, true,  true,  1u},
        {"look.particles",        "Particles",         3,  1, 0, true,  false, 1u},
        {"look.scene",            "Scene appearance",  3,  1, 1, true,  false, 1u},
        {"look.color_film",       "Color & film",      3,  1, 3, true,  true,  1u},
        {"look.debug",            "Debug view",        3,  0, 3, true,  false, 1u},
        {"export.stills",         "Preview and stills",4,  0, 0, true,  false, 3u},
        {"export.capture",        "Capture",           4,  0, 1, true,  false, 3u},
        {"export.source",         "Camera source",     4,  0, 2, true,  false, 3u},
        {"export.layers",         "Capture layers",    4,  1, 0, true,  false, 3u},
        {"scene.objects",         "Scene objects",     6,  0, 0, true,  false, 2u},
        {"scene.inspector",       "Inspector",         6,  0, 1, true,  false, 2u},
        {"library.assets",        "Asset browser",     10, 0, 0, false, false, 2u},
        {"weather.weather",       "Weather",           11, 0, 0, false, false, 3u},
        {"weather.wind",          "Wind",              11, 0, 1, true,  false, 3u},
        {"weather.precipitation", "Precipitation",     11, 0, 2, true,  false, 3u},
        {"weather.fog",           "Fog",               11, 0, 3, true,  false, 3u},
        {"weather.sky",           "Sky",               11, 0, 4, true,  false, 3u},
        {"weather.ground",        "Ground and haze",   11, 0, 5, true,  false, 3u},
        {"weather.lens",          "Lens",              11, 0, 6, true,  false, 3u},
        {"weather.particles",     "Particles",         11, 0, 7, true,  false, 3u},
        {"fx.preview",            "Stage FX",          8,  0, 0, true,  false, 2u},
        {"fx.filter",             "Live FX filter",    8,  1, 0, true,  false, 3u},
        {"rig.quick",             "Quick pose",        7,  0, 0, true,  true,  2u},
        {"rig.ik",                "Limb IK",           7,  0, 1, true,  true,  2u},
        {"rig.hands",             "Hands",             7,  0, 2, true,  true,  2u},
        {"rig.face",              "Face",              7,  0, 3, true,  true,  2u},
        {"rig.extras",            "Extras",            7,  0, 4, true,  true,  2u},
        {"rig.appearance",        "Appearance",        7,  0, 5, true,  true,  2u},
        {"rig.bone",              "Selected bone",     7,  0, 6, true,  false, 2u},
        {"settings.gizmos",       "Viewport gizmos",   9,  0, 0, false, false, 2u},
        {"export.film",           "Film sequence",     4,  1, 1, true,  true,  3u},
        {"export.queue",          "Render queue",      4,  1, 2, true,  true,  3u},
        {"map.pieces",            "Map pieces",        15, 0, 0, false, false, 3u},
        {"map.lamps",             "Map lamps",         15, 0, 1, false, false, 3u},
        {"export.anim_mod",       "Animation mod (.vpk)", 4, 1, 3, true, true, 2u},
        {"rig.shader",            "Shader",            7,  0, 7, true,  true,  2u},
        {"look.hero_shader",      "Hero shader",       3,  1, 4, true,  true,  1u},
        {"map.sun",               "Sun & Ray Shadows", 15, 0, 2, true,  true,  3u},
    };
    static constexpr std::uint8_t home_tab_for(int sec, int mode) noexcept {
        if (sec == int(KaraSection::FxFilter) && mode == 0)
            return 3u; // Replay: Look drawer
        return (sec >= 0 && std::size_t(sec) < kKaraSectionCount) ? kSectionMeta[sec].home_tab : 0u;
    }
    static constexpr std::uint8_t home_col_for(int sec, int mode) noexcept {
        if (sec == int(KaraSection::FxFilter) && mode == 0)
            return 1u; // Replay: Look right column
        return (sec >= 0 && std::size_t(sec) < kKaraSectionCount) ? kSectionMeta[sec].home_col : 0u;
    }
    static constexpr int home_order_for(int sec, int mode) noexcept {
        if (sec == int(KaraSection::FxFilter) && mode == 0)
            return 2; // Replay: below Particles (0) and Scene appearance (1)
        return (sec >= 0 && std::size_t(sec) < kKaraSectionCount) ? kSectionMeta[sec].home_order : 0;
    }
    static constexpr bool legacy_default_collapsed_for(int sec, int mode) noexcept {
        if (sec == int(KaraSection::FxFilter) && mode == 0)
            return true; // Upgrading users keep Look compact when Live FX filter is added
        return (sec >= 0 && std::size_t(sec) < kKaraSectionCount)
                   ? kSectionMeta[sec].legacy_default_collapsed
                   : false;
    }
    static int find_section_by_id(const char* id) noexcept {
        if (!id) return -1;
        for (std::size_t i = 0; i < kKaraSectionCount; ++i)
            if (std::strcmp(kSectionMeta[i].id, id) == 0)
                return int(i);
        return -1;
    }
    static constexpr bool section_in_mode(int sec, int mode) noexcept {
        return sec >= 0 && std::size_t(sec) < kKaraSectionCount &&
               (kSectionMeta[sec].mode_mask & (mode == 1 ? 2u : 1u)) != 0u;
    }
    static constexpr bool is_customizable_tab(unsigned tab, int mode = 0) noexcept {
        if (mode == 1)
            return tab == 4u || tab == 6u || tab == 7u || tab == 8u || tab == 9u || tab == 10u ||
                   tab == 11u || tab == 15u;
        return tab <= 4u || tab == 11u || tab == 15u;
    }
    static constexpr int tab_max_cols(unsigned tab, int mode = 0) noexcept {
        if (mode == 1)
            return (tab == 4u || tab == 8u) ? 2 : 1;
        return (tab == 3u || tab == 4u) ? 2 : 1;
    }
    static const char* customizable_tab_name(unsigned tab) noexcept {
        static constexpr const char* kNames[16] = {
            "Camera", "Follow", "Bone", "Look", "Export", "Campaths",
            "Scene",  "Rig",    "FX",   "Settings", "Library", "Weather",
            "Stage",  "Camera", "Viewport", "Map"};
        return tab < 16u ? kNames[tab] : "Drawer";
    }
    static constexpr int rig_kara_section_for_pose(int pose_sec) noexcept {
        switch (pose_sec) {
        case 0: return int(KaraSection::RigQuick);
        case 1: return int(KaraSection::RigHands);
        case 2: return int(KaraSection::RigFace);
        case 3: return int(KaraSection::RigExtras);
        case 4: return int(KaraSection::RigBone);
        case 5: return int(KaraSection::RigIk);
        case 6: return int(KaraSection::RigAppearance);
        case 7: return int(KaraSection::RigShader);
        default: return -1;
        }
    }
    static constexpr int rig_pose_for_kara_section(int sec) noexcept {
        switch (static_cast<KaraSection>(sec)) {
        case KaraSection::RigQuick: return 0;
        case KaraSection::RigHands: return 1;
        case KaraSection::RigFace: return 2;
        case KaraSection::RigExtras: return 3;
        case KaraSection::RigBone: return 4;
        case KaraSection::RigIk: return 5;
        case KaraSection::RigAppearance: return 6;
        case KaraSection::RigShader: return 7;
        default: return -1;
        }
    }
    static constexpr int weather_tab_for_kara_section(int sec) noexcept {
        switch (static_cast<KaraSection>(sec)) {
        case KaraSection::WeatherMain:
        case KaraSection::WeatherWind:
        case KaraSection::WeatherPrecip: return 0;
        case KaraSection::WeatherFog:
        case KaraSection::WeatherSky: return 1;
        case KaraSection::WeatherGround:
        case KaraSection::WeatherLens: return 2;
        case KaraSection::WeatherParticles: return 3;
        default: return -1;
        }
    }
    struct SectionLayout {
        int mode = 0; // 0 = Replay/Camera top rail, 1 = Stage side rails
        struct Dock {
            std::uint8_t tab = 0;
            std::uint8_t col = 0;
            int order = 0;
        };
        struct Float {
            bool active = false;
            float x = 140.f;
            float y = 110.f;
            int z = 0;
            float measured_h = -1.f;
            float measured_scale = 0.f;
            bool measured_collapsed = false;
        };
        struct Drag {
            bool pending = false;
            bool active = false;
            int section = -1;
            bool from_float = false;
            bool from_grip = false;
            ImVec2 press_mouse{};
            ImVec2 grab_offset{};
            bool has_target = false;
            int target_tab = -1;
            int target_col = 0;
            int target_index = 0;
            float line_x0 = 0.f;
            float line_x1 = 0.f;
            float line_y = 0.f;
            bool pill_drop = false;
            int pill_hover_tab = -1;
            int spring_tab = -1;
            double spring_since = 0.0;
        } drag;
        struct SlotBox {
            int section = -1;
            int tab = -1;
            int col = 0;
            int index = 0;
            ImRect rect{};
        };
        struct ColBox {
            int tab = -1;
            int col = 0;
            ImRect rect{};
        };
        std::array<Dock, kKaraSectionCount> dock{};
        std::array<Float, kKaraSectionCount> floated{};
        std::array<bool, kKaraSectionCount> collapsed{};
        std::array<bool, kKaraSectionCount> hidden{};
        std::array<float, kKaraSectionCount> chrome_hover{};
        std::array<ImVec4, kKaraSectionCount> float_rects{};
        std::vector<SlotBox> frame_slots;
        std::vector<ColBox> frame_cols;
        int next_z = 1;
        bool initialized = false;
        int context_section = -1;
        bool open_context_popup = false;
        ImVec2 context_pos{};
        bool dirty_measure = false;
        bool dirty_save = false;

        explicit SectionLayout(int m = 0) noexcept : mode(m) {}

        void ensure_init(bool use_legacy_defaults = false) noexcept {
            if (initialized) return;
            reset(false, use_legacy_defaults);
        }
        void reset(bool mark_dirty = true, bool use_legacy_defaults = false) noexcept {
            for (std::size_t i = 0; i < kKaraSectionCount; ++i) {
                dock[i] = {home_tab_for(int(i), mode), home_col_for(int(i), mode),
                           home_order_for(int(i), mode)};
                floated[i] = {};
                collapsed[i] = use_legacy_defaults ? legacy_default_collapsed_for(int(i), mode)
                                                   : kSectionMeta[i].default_collapsed;
                hidden[i] = false;
                chrome_hover[i] = 0.f;
                float_rects[i] = ImVec4();
            }
            drag = {};
            context_section = -1;
            open_context_popup = false;
            initialized = true;
            if (mark_dirty) {
                dirty_measure = true;
                dirty_save = true;
            }
        }
        bool any_customized() const noexcept {
            if (!initialized) return false;
            for (std::size_t i = 0; i < kKaraSectionCount; ++i) {
                if (!section_in_mode(int(i), mode)) continue;
                if (floated[i].active || hidden[i] ||
                    collapsed[i] != kSectionMeta[i].default_collapsed ||
                    dock[i].tab != home_tab_for(int(i), mode) ||
                    dock[i].col != home_col_for(int(i), mode) ||
                    dock[i].order != home_order_for(int(i), mode))
                    return true;
            }
            return false;
        }
        bool any_floating() const noexcept {
            if (!initialized) return false;
            for (std::size_t i = 0; i < kKaraSectionCount; ++i)
                if (section_in_mode(int(i), mode) && floated[i].active && !hidden[i])
                    return true;
            return false;
        }
        void sections_in(unsigned tab, int col, std::vector<int>& out) const {
            out.clear();
            for (std::size_t i = 0; i < kKaraSectionCount; ++i) {
                if (!section_in_mode(int(i), mode)) continue;
                if (hidden[i] || floated[i].active) continue;
                if (dock[i].tab == tab && dock[i].col == col)
                    out.push_back(int(i));
            }
            std::sort(out.begin(), out.end(), [&](int a, int b) {
                if (dock[a].order != dock[b].order)
                    return dock[a].order < dock[b].order;
                return a < b;
            });
        }
        int visible_columns(unsigned tab, int out_cols[2]) const noexcept {
            const int max_cols = tab_max_cols(tab, mode);
            if (!initialized) {
                out_cols[0] = 0;
                if (max_cols > 1) {
                    out_cols[1] = 1;
                    return 2;
                }
                return 1;
            }
            bool has[2]{false, false};
            for (std::size_t i = 0; i < kKaraSectionCount; ++i) {
                if (!section_in_mode(int(i), mode)) continue;
                if (hidden[i] || floated[i].active) continue;
                if (dock[i].tab == tab && dock[i].col < 2u)
                    has[dock[i].col] = true;
            }
            if (drag.active && max_cols > 1) {
                out_cols[0] = 0;
                out_cols[1] = 1;
                return 2;
            }
            int count = 0;
            if (has[0]) out_cols[count++] = 0;
            if (has[1]) out_cols[count++] = 1;
            if (count == 0) {
                out_cols[0] = 0;
                return 1;
            }
            return count;
        }
        int drawer_cols(unsigned tab) const noexcept {
            int cols[2]{};
            return visible_columns(tab, cols);
        }
        void renormalize_col(unsigned tab, int col) {
            std::vector<int> list;
            sections_in(tab, col, list);
            for (int k = 0; k < int(list.size()); ++k)
                dock[list[k]].order = k;
        }
        void dock_at(int sec, unsigned tab, int col, int index) {
            if (!section_in_mode(sec, mode) || !is_customizable_tab(tab, mode)) return;
            ensure_init();
            const int max_cols = tab_max_cols(tab, mode);
            col = std::clamp(col, 0, max_cols - 1);
            const unsigned old_tab = dock[sec].tab;
            const int old_col = dock[sec].col;
            floated[sec].active = false;
            hidden[sec] = false;
            std::vector<int> target_list;
            sections_in(tab, col, target_list);
            target_list.erase(std::remove(target_list.begin(), target_list.end(), sec),
                              target_list.end());
            const int clamped = std::clamp(index, 0, int(target_list.size()));
            target_list.insert(target_list.begin() + clamped, sec);
            dock[sec].tab = std::uint8_t(tab);
            dock[sec].col = std::uint8_t(col);
            for (int k = 0; k < int(target_list.size()); ++k)
                dock[target_list[k]].order = k;
            if (old_tab != tab || old_col != col)
                renormalize_col(old_tab, old_col);
            dirty_measure = true;
            dirty_save = true;
        }
        bool move_in_column(int sec, int delta) {
            if (!section_in_mode(sec, mode) || floated[sec].active || hidden[sec]) return false;
            ensure_init();
            std::vector<int> list;
            sections_in(dock[sec].tab, dock[sec].col, list);
            auto it = std::find(list.begin(), list.end(), sec);
            if (it == list.end()) return false;
            const int idx = int(it - list.begin());
            const int next = idx + delta;
            if (next < 0 || next >= int(list.size())) return false;
            dock_at(sec, dock[sec].tab, dock[sec].col, next);
            return true;
        }
        void pop_out(int sec, float x, float y) {
            if (!section_in_mode(sec, mode)) return;
            ensure_init();
            floated[sec].active = true;
            floated[sec].x = x;
            floated[sec].y = y;
            floated[sec].z = ++next_z;
            hidden[sec] = false;
            renormalize_col(dock[sec].tab, dock[sec].col);
            dirty_measure = true;
            dirty_save = true;
        }
        void return_home(int sec) {
            if (!section_in_mode(sec, mode)) return;
            ensure_init();
            dock_at(sec, home_tab_for(sec, mode), home_col_for(sec, mode),
                    home_order_for(sec, mode));
        }
        void toggle_collapse(int sec) {
            if (!section_in_mode(sec, mode)) return;
            ensure_init();
            collapsed[sec] = !collapsed[sec];
            dirty_measure = true;
            dirty_save = true;
        }
        void set_hidden(int sec, bool hide) {
            if (!section_in_mode(sec, mode)) return;
            ensure_init();
            hidden[sec] = hide;
            if (hide) floated[sec].active = false;
            dirty_measure = true;
            dirty_save = true;
        }
        void bring_to_front(int sec) {
            if (!section_in_mode(sec, mode)) return;
            if (floated[sec].active)
                floated[sec].z = ++next_z;
        }
    };
    SectionLayout sections{0};
    SectionLayout stage_sections{1};
    SectionLayout& sections_for(int mode) noexcept {
        return mode == 1 ? stage_sections : sections;
    }
    const SectionLayout& sections_for(int mode) const noexcept {
        return mode == 1 ? stage_sections : sections;
    }
    bool any_sections_customized() const noexcept {
        return sections.any_customized() || stage_sections.any_customized();
    }
    void reset_all_sections(bool mark_dirty = true) noexcept {
        sections.reset(mark_dirty);
        stage_sections.reset(mark_dirty);
    }
    void sync_rig_pose_toggle(int section_idx) noexcept {
        const int ps = rig_pose_for_kara_section(section_idx);
        if (ps < 0)
            return;
        auto& sec = stage_sections;
        const bool docked_in_rig = !sec.floated[section_idx].active && sec.dock[section_idx].tab == 7u;
        if (!sec.collapsed[section_idx]) {
            if (docked_in_rig) {
                for (int k = 0; k < 7; ++k) {
                    const int ks = rig_kara_section_for_pose(k);
                    if (ks >= 0 && ks != section_idx && !sec.floated[ks].active &&
                        sec.dock[ks].tab == 7u)
                        sec.collapsed[ks] = true;
                }
                sec.dirty_measure = true;
            }
            sandbox.pose_section = ps;
            sandbox.pose_section_scroll_reset = true;
        } else if (sandbox.pose_section == ps) {
            int fallback = -1;
            for (int k = 0; k < 7; ++k) {
                const int ks = rig_kara_section_for_pose(k);
                if (ks >= 0 && !sec.collapsed[ks] && !sec.hidden[ks] && !sec.floated[ks].active &&
                    sec.dock[ks].tab == 7u) {
                    fallback = k;
                    break;
                }
            }
            sandbox.pose_section = fallback;
        }
    }
    int pose_lib_mask = 0;
    int cut_attach_role = 0;
    int cut_attach_point = 0;
    std::uint8_t anim_default_move_easing = 0;
    bool cut_attach_lock = false;
    int weather_tab = 0;
    int weather_section = -1;
    std::uint64_t fx_selected_hash = 0;
    bool lens_open = false;
    bool atmo_open = false;
    double fog_edit[3]{};
    bool fog_dirty = false;
    double fog_commit_at = 0, fog_hold_until = -1;
    double sky_tint_edit[3]{1, 1, 1};
    bool sky_tint_dirty = false;
    double sky_tint_commit_at = 0, sky_tint_hold_until = -1;
    bool sky_lock_sun = false;
    bool sky_lock_dirty = false;
    unsigned sky_lock_sun_idx = 0;
    double sky_lock_prev_yaw = -1.0;
    CameraPose sky_lock_sun_pose{};
    bool reset = false, clear = false, remove = false;
    unsigned selected = ~0u;
    std::uint32_t revision = 0, confirm_revision = 0, confirm_selected = 0;
    std::uint32_t follow_handle = 0;
    float follow[3]{135, 34, 0};
    double follow_published[3]{-1, 0, 0};
    int follow_mode = 0;
    bool follow_custom = false;
    bool follow_steady = false;
    int follow_pub_mode = -1;
    int follow_pub_custom = -1;
    int follow_pub_steady = -1;
    bool measuring = false;
    unsigned page = 0;
    SandboxUiState sandbox;
    // Smooth chrome fade channels:
    // - ui_fade_alpha: 1.0 -> 0.14 during library placement drag (omega 39.27)
    // - see_through_alpha: 1.0 -> 0.30 on RMB hold (70ms viewport / 200ms overlay) or >=3px 3D drag
    // - bar_over_alpha: 1.0 -> 0.40 when an open drawer overlaps the bottom bar
    float ui_fade_alpha = 1.f;
    float used_height = 0;
    float object_height = 920;
    float see_through_alpha = 1.f;
    float bar_over_alpha = 1.f;
    bool rmb_hold_down = false;
    bool rmb_hold_over_viewport = false;
    bool rmb_hold_active = false;
    bool rmb_hold_suppress_menu = false;
    bool drag_3d_see_active = false;
    bool bar_under_drawer = false;
    double rmb_hold_started = 0.0;
    ImVec2 rmb_press_mouse{};
    std::uint32_t rig_last_char_uid = 0;
    // Replay Bar v5 / Customise / Shortcuts / Anim clip tinting state (Kara prototype).
    bool bar_collapsed = false;
    bool bar_drag_active = false;
    ImVec2 bar_drag_raw_offset{};
    bool custom_panel_drag_active = false;
    ImVec2 custom_panel_raw_offset{};
    bool keys_panel_drag_active = false;
    ImVec2 keys_panel_raw_offset{};
    float bar_lane_h = 32.f;
    bool bar_side_dragging = false;
    float bar_side_grab_y = 0.f;
    float bar_side_origin_h = 32.f;
    bool anim_len_dragging = false;
    float anim_len_grab_x = 0.f;
    float anim_len_origin = 0.f;
    float anim_len_live = 0.f;
    bool anim_dur_editing = false;
    char anim_dur_draft[24]{};
    bool curve_solo = false;
    int curve_bar_drag = 0;
    float curve_bar_press_x = 0.f;
    double curve_bar_start = 0.0;
    double curve_bar_end = 0.0;
    ImVec4 bar_part_rects[kPartCount]{};
    bool customise_open = false;
    bool shortcuts_open = false;
    int customise_preset = 0;
    std::uint64_t bar_hidden_mask = 0;
    std::uint64_t bar_mine_mask = 0;
    int customise_hover_part = -1;
    bool jump_early_3s = true;
    std::uint32_t jump_filter_mask = 0x7u;
    bool bar_resume_dismissed = false;
    int killfeed_preview_frame = -1;
    int anim_clip_tool = 0;
    ImVec2 custom_panel_offset{};
    ImVec2 keys_panel_offset{};
    std::map<std::uint64_t, int> anim_clip_tint;
    std::map<std::uint32_t, bool> anim_row_locked;
    bool stage_floor_grid = true;
    bool stage_look_cam = false;
    bool stage_vtools_custom_pos = false;
    bool stage_vnav_custom_pos = false;
    ImVec2 stage_vtools_pos{};
    ImVec2 stage_vnav_pos{};
    bool stage_vtools_dragging = false;
    bool stage_vnav_dragging = false;
    ImVec2 stage_strip_grab{};
    bool stage_ball_dragging = false;
    bool stage_ball_moved = false;
    ImVec2 stage_ball_start{};
    int stage_ball_hover_face = -1;
    bool stage_vnav_zoom_dragging = false;
    bool stage_vnav_pan_dragging = false;
    ImVec2 stage_vnav_drag_last{};
    float stage_tools_alpha = 0.f;
    struct Spring {
        float value = 0.f;
        float velocity = 0.f;
        float target = 0.f;
        bool initialized = false;
        void snap(float v) noexcept {
            value = target = v;
            velocity = 0.f;
            initialized = true;
        }
        void set(float t, bool keep_velocity = true) noexcept {
            if (!initialized) {
                snap(t);
                return;
            }
            if (t != target) {
                if (!keep_velocity && (t - value) * velocity < 0.f)
                    velocity = 0.f;
                target = t;
            }
        }
        void kick(float frac, float omega) noexcept {
            if (!initialized || frac <= 0.f)
                return;
            const float d = target - value;
            if (std::abs(d) <= 1e-4f)
                return;
            const float want = frac * omega * d;
            if (want > 0.f)
                velocity = std::max(velocity, want);
            else
                velocity = std::min(velocity, want);
        }
        void step(float dt, float omega, bool snap_immediate, bool clamp = true,
                  float rest_x = 0.0005f, float rest_v = 0.005f, float zeta = 1.0f,
                  float wall_lo = -1.0e9f, float wall_hi = 1.0e9f) noexcept {
            if (!initialized) {
                snap(target);
                return;
            }
            if (snap_immediate || dt <= 0.f) {
                value = target;
                velocity = 0.f;
                return;
            }
            dt = std::min(dt, 0.05f);
            const float x0 = value - target;
            if (zeta >= 0.999f && zeta <= 1.001f) {
                if (clamp) {
                    if (x0 > 0.f && velocity < -omega * x0)
                        velocity = -omega * x0;
                    else if (x0 < 0.f && velocity > -omega * x0)
                        velocity = -omega * x0;
                }
                const float e = std::exp(-omega * dt);
                const float c2 = velocity + omega * x0;
                const float x1 = e * (x0 + c2 * dt);
                const float v1 = e * (velocity - omega * c2 * dt);
                value = target + x1;
                velocity = v1;
            } else if (zeta < 1.0f) {
                const float wd = omega * std::sqrt(std::max(1e-6f, 1.0f - zeta * zeta));
                const float e = std::exp(-zeta * omega * dt);
                const float c = std::cos(wd * dt);
                const float sn = std::sin(wd * dt);
                const float B = (velocity + zeta * omega * x0) / wd;
                const float x1 = e * (x0 * c + B * sn);
                const float v1 = e * ((B * wd - zeta * omega * x0) * c -
                                      (x0 * wd + zeta * omega * B) * sn);
                value = target + x1;
                velocity = v1;
            } else {
                const float sq = std::sqrt(std::max(1e-6f, zeta * zeta - 1.0f));
                const float r1 = -omega * (zeta - sq);
                const float r2 = -omega * (zeta + sq);
                const float c1 = (velocity - r2 * x0) / (r1 - r2);
                const float c2 = x0 - c1;
                const float e1 = std::exp(r1 * dt);
                const float e2 = std::exp(r2 * dt);
                value = target + c1 * e1 + c2 * e2;
                velocity = c1 * r1 * e1 + c2 * r2 * e2;
            }
            if (value < wall_lo) {
                value = wall_lo;
                if (velocity < 0.f)
                    velocity = 0.f;
            } else if (value > wall_hi) {
                value = wall_hi;
                if (velocity > 0.f)
                    velocity = 0.f;
            }
            if (std::abs(value - target) < rest_x && std::abs(velocity) < rest_v) {
                value = target;
                velocity = 0.f;
            }
        }
        bool settled(float rest_x = 0.001f, float rest_v = 0.01f) const noexcept {
            return !initialized ||
                   (std::abs(value - target) < rest_x && std::abs(velocity) < rest_v);
        }
    };
    static constexpr unsigned kTabs = 16;
    Spring open_spring[kTabs];
    Spring hover_spring[kTabs];
    Spring press_spring[kTabs];
    Spring height_spring[kTabs];
    Spring gutter_spring[kTabs];
    Spring off_edge_spring[kTabs];
    Spring slot_spring[kTabs];
    // Per-tab room-first open delay (OUT_SEEN 110ms), close-then-return delay (120/185ms),
    // and Stage per-ring wave recede delay (40ms * 0.84^ring).
    float open_delay[kTabs]{};
    float close_delay[kTabs]{};
    float stage_recede_delay[kTabs]{};
    bool stage_recede_want[kTabs]{};
    // Stage vertical group lift springs (left/right edge) + vertical drag offset.
    Spring stage_fit_spring[2];
    float stage_drawer_y_offset = 0.f;
    bool stage_drawer_y_dragging = false;
    float stage_drawer_y_grab_mouse = 0.f;
    float stage_drawer_y_grab_origin = 0.f;
    int stage_anchor_tab[2]{-1, -1};
    float stage_anchor_y[2]{0.f, 0.f};
    Spring stage_vtools_x, stage_vtools_y;
    Spring stage_vnav_x, stage_vnav_y;
    int pending_open_tab = -1;
    // Debounce single-frame transient state.busy so clicking controls never blinks 45% alpha.
    double busy_since = 0.0;
    float icon_hover[kTabs]{};
    struct ModeSwitch {
        int phase = 0;
        int target_mode = 0;
        Spring slide;
    } mode_switch;
    // Replay Bar v5 smooth fold, height morph, tab width, gliding thumb, and camera chip springs.
    Spring bar_fold_spring;
    Spring bar_height_spring;
    Spring tab_w_spring;
    Spring tab_glide_spring;
    float cam_chip_on[64]{};
    float cam_chip_vel[64]{};
    bool bar_view_smooth_init = false;
    double bar_view_a = 0.0;
    double bar_view_b = 0.0;
    // Drag-to-reorder state shared by Replay top rail (horizontal) and Stage
    // side edges (vertical + cross-edge). Held button follows 1:1 with no
    // carrier/shadow; A18 slack offset decays threshold travel smoothly; A7
    // 100 ms ring buffer tracks framerate-independent throw velocity.
    struct RailDrag {
        struct Sample {
            double t = 0.0;
            float pos = 0.f;
        };
        static constexpr int kMaxSamples = 32;
        bool pending = false;
        bool active = false;
        bool suppress_click = false;
        unsigned tab = ~0u;
        int mode = 0;
        int origin_group = 0;
        int current_group = 0;
        ImVec2 press_mouse{};
        float origin_axis = 0.f;
        float grab_offset = 0.f;
        float current_pos = 0.f;
        float raw_pos = 0.f;
        float velocity = 0.f;
        Spring slack;
        Sample samples[kMaxSamples]{};
        int sample_head = 0;
        int sample_count = 0;
        std::vector<unsigned> saved_left;
        std::vector<unsigned> saved_right;
        void clear_samples() noexcept {
            sample_head = 0;
            sample_count = 0;
            velocity = 0.f;
        }
        void push_sample(double now, float pos) noexcept {
            samples[sample_head] = {now, pos};
            sample_head = (sample_head + 1) % kMaxSamples;
            if (sample_count < kMaxSamples)
                ++sample_count;
        }
        float compute_velocity(double now, float cap) const noexcept {
            if (sample_count < 2)
                return 0.f;
            const int newest_idx = (sample_head - 1 + kMaxSamples) % kMaxSamples;
            const Sample newest = samples[newest_idx];
            if (now - newest.t > 0.060)
                return 0.f;
            Sample oldest = newest;
            double last_move_t = newest.t;
            bool moved = false;
            for (int k = 1; k < sample_count; ++k) {
                const int idx = (newest_idx - k + kMaxSamples) % kMaxSamples;
                const Sample s = samples[idx];
                if (now - s.t > 0.100)
                    break;
                if (!moved && std::abs(newest.pos - s.pos) > 0.25f) {
                    moved = true;
                    last_move_t = newest.t;
                }
                oldest = s;
            }
            if (!moved || (now - last_move_t) > 0.060)
                return 0.f;
            const double span = newest.t - oldest.t;
            if (span < 1e-4)
                return 0.f;
            const float v = float((newest.pos - oldest.pos) / span);
            return std::clamp(v, -cap, cap);
        }
    } drag;
    float alpha[kTabs]{};
    bool measured[kTabs]{};
    float measured_width[kTabs]{};
    bool send(EditorAction action, double value = 0, const CameraPose* pose = nullptr) {
        if (measuring || (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled))
            return false;
        anim_sync_playhead(action);
        if (!editor_enqueue(action, value, pose))
            return false;
        switch (action) {
        case EditorAction::SceneSandboxRigControl:
        case EditorAction::SceneSandboxRigBone:
        case EditorAction::SceneSandboxRigDetail:
        case EditorAction::SceneSandboxRigIk:
        case EditorAction::SceneSandboxRigFacePins:
        case EditorAction::SceneSandboxRigIkSpace:
        case EditorAction::SceneSandboxRigClip:
        case EditorAction::SceneSandboxRigFreeze:
        case EditorAction::SceneSandboxRigPreset:
        case EditorAction::SceneSandboxRigMirror:
        case EditorAction::SceneSandboxRigPoseLib:
            sandbox.rig_reset_uid = 0;
            sandbox.rig_reset_until = -1;
            sandbox.rig_reset_had_poses = false;
            break;
        case EditorAction::UndoShot:
        case EditorAction::RedoShot:
        case EditorAction::UnifiedTimelineHistory:
            for (auto& entry : numbers) {
                if (!entry.second.active) {
                    entry.second.pending_until = 0;
                    entry.second.streaming = false;
                }
            }
            break;
        default:
            break;
        }
        return true;
    }
    struct PoseArg {
        double v;
        template <class T> constexpr PoseArg(T x) noexcept : v(double(x)) {}
    };
    bool send_pose(EditorAction action, double value = 0,
                   std::initializer_list<PoseArg> args = {}) {
        CameraPose p{};
        std::size_t i = 0;
        for (PoseArg a : args)
            if (i < p.size())
                p[i++] = a.v;
        return send(action, value, &p);
    }
    Number& number(const char* id, double published, bool scene_owned = false) {
        auto& n = numbers[ImGui::GetID(id)];
        if (scene_owned)
            n.scene_owned = true;
        const double now = ImGui::GetTime();
        const bool landed = std::abs(n.value - published) <= 1e-3;
        const bool external_change = !n.streaming && n.published != published;
        if (!n.active && (n.pending_until <= now || landed || external_change)) {
            n.value = published;
            n.pending_until = 0;
            n.streaming = false;
        }
        n.published = published;
        return n;
    }
    Number& scene_number(const char* id, double published) {
        return number(id, published, true);
    }
    void finish(Number& n, const rail_fields::Edit& e, EditorAction action) {
        n.active = e.active;
        if (e.released && send(action, n.value))
            n.pending_until = ImGui::GetTime() + 1;
    }
};
void clip_browser_frame(RailDesignState& d, bool cancel = false) noexcept;
void clip_popup_close(RailDesignState& d) noexcept;
void viewport_settings_load(SandboxUiState& sandbox, const std::string& dir);
void viewport_settings_save(const SandboxUiState& sandbox);
}
