#pragma once
#include "dolly_anim_keys.hpp"
#include "dolly_clip_browse.hpp"
#include "dolly_rail_fields.hpp"
#include "dolly_rig_appearance.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_sandbox_catalog.hpp"
#include "dolly_sound_catalog.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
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

// The world frame a held prop rides on: its parent's live socket or any-bone
// frame, else the parent row's root while that rig is not published. False
// for a free prop or a parent that is gone (dolly_sandbox_scene_ui.cpp).
bool sandbox_held_frame(const SceneSandboxConfig& scene, unsigned scene_count,
                        const rig::PoseConfig* poses, std::uint32_t uid,
                        rig::BoneTransform& frame);
// The world transform of any placed object, walking its parent chain up to
// depth 8 (handles multi-level / triple parenting without collapsing to local).
bool sandbox_object_world_frame(const SceneSandboxConfig& scene, unsigned scene_count,
                                const rig::PoseConfig* poses, std::uint32_t uid,
                                rig::BoneTransform& frame);
// Scene drawer: the three pages of the left-edge slide-out and everything the
// asset browser, viewport gizmos and inspector keep between frames.
struct SandboxGizmoDrag {
    bool active = false;
    bool moved_3px = false;
    int mode = 0; // 0 move, 1 rotate, 2 scale, 3 all (T)
    // -1 free camera-plane handle, 0/1/2 the selected Move axis.
    int axis = -1;
    // Scrub keys held (scrub::Mods::bits): Ctrl fine 0.2x, Shift fast 2.5x, Alt
    // snap (16 u move, 15 deg rotate, 0.25x scale). A change re-anchors `base`.
    unsigned mods = 0;
    std::uint32_t uid = 0;
    double live[7] = {0, 0, 0, 0, 0, 0, 1}; // x, y, z, pitch, yaw, roll, scale
    ImVec2 base_mouse{};
    double base[7] = {0, 0, 0, 0, 0, 0, 1};
    // Pose when the gesture started. `base` re-anchors on every modifier change
    // and every wheel push / pull, so the readout measures from here instead.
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
    // Modal Rotate: the accumulated screen turn (degrees, before snapping)
    // and the last pointer angle around the object's projected centre.
    double turn = 0;
    double prev_angle = 0;
    // Modal Scale: the pointer's start distance from the projected centre.
    double start_distance = 0;
    // Modal Rotate, R pressed again: gimbal-free trackball. The orientation
    // lives in a unit quaternion (w, x, y, z) composed from the pointer's
    // frame-to-frame travel (`trackball_mouse` is last frame's pointer).
    bool trackball = false;
    double trackball_q[4] = {1, 0, 0, 0};
    ImVec2 trackball_mouse{};
    // Move with Ctrl held: the origin follows the depth surface (or map
    // ground) under the pointer. `surface_hit` is whether this frame found
    // one; without it the move falls back to the plain move.
    bool surface_snap = false;
    bool surface_hit = false;
    // This frame's snap target: the world point and whether it came from the
    // depth surface (0: roofs, stairs, props) or the map ground plane (1); the
    // viewport marks it with a ring and a Surface / Ground badge.
    int surface_source = -1;
    double surface_point[3]{};
    // The frame the modal HUD pill / axis guide was last drawn (tests).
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
    // A tab click is optimistic for a moment: the editor answers with the next
    // publication. Without this guard a lagging block would flip the page back.
    bool mode_request_pending = false;
    double mode_request_until = 0;
    int mode_request = 0;
    int source = 0; // 0 Props, 1 Lights, 2 Characters, 3 Audio
    sandbox_catalog::Filter filter = sandbox_catalog::Filter::All;
    sandbox_catalog::CharFilter char_filter = sandbox_catalog::CharFilter::Heroes;
    char search[64]{};
    struct SoundBrowserState {
        sound_catalog::Catalog catalog;
        int tab = 0;            // 0 Convos, 1 VO, 2 Abilities, 3 Weapons
        int hero_idx = 0;       // 0 = All heroes
        int selected_hero_group = -1;     // Level 1 -> Level 2 index into catalog.convo_heroes
        int selected_partner_group = -1;  // Level 2 -> Level 3 index into hero_group.partners
        int selected_convo = -1;          // active ConversationChain index
        char search[64]{};
        bool scan_requested = false;
        double last_poll = 0.0;
        std::string filter_key;
        std::vector<int> filtered_convos;
        std::vector<int> filtered_rows;
    } sound;
    int tool = 0;
    // Placement is presentation-local until an object is placed.
    bool ground = true;
    bool snap_grid = true;
    bool snap_angle = true;
    // A tile press starts this drag; the viewport overlay resolves the drop.
    bool drag_active = false;
    int drag_kind = 0; // 0 prop, 1 light
    std::uint32_t drag_id = 0;
    char drag_name[64]{};
    // The dragged prop's stock model (the live 3D preview), whether it is a
    // character (previewed in its idle pose) and the yaw R / Shift+R turn it
    // by before the drop. `drag_preview_live`: the runtime holds a preview
    // this gesture must hand off or clear.
    char drag_model[256]{};
    bool drag_is_character = false;
    float drag_yaw = 0.0f;
    bool drag_preview_live = false;
    // The ImGui frame that last staged a held light tile's helper (tests).
    int drag_light_helper_frame = -1;
    // Wheel depth for Distance drops, kept for the session (48..4000 u). A
    // wheel notch during a Surface/Ground tile drag lifts that drag off the
    // surface into Distance mode at the surface's own depth.
    double place_distance = 600.0;
    bool drag_distance_override = false;
    bool prewarm_sent = false;
    // Published selection, with a short guard after a click so a lagging
    // publication cannot snap the inspector back to the previous object.
    unsigned selected = ~0u;
    bool select_pending = false;
    double select_pending_until = 0;
    std::uint32_t select_pending_seq = 0;
    std::uint32_t mirror_uid = 0;
    bool light_aim = false;
    // Inspector mirrors. They only track publication while no slider owns them.
    double pose[7] = {0, 0, 0, 0, 0, 0, 1};
    bool pose_editing = false;
    double pose_pending_until = -1;
    double pose_sent_at = 0;
    double cone_sent_at = 0;
    double color[3] = {1, .85, .65};
    bool color_editing = false;
    double color_pending_until = -1;
    // Filtered catalog indices. Rebuilt only when the query, filter or catalog
    // generation changed; never per frame.
    std::vector<std::uint32_t> visible;
    std::string visible_key;
    std::uint64_t visible_generation = ~std::uint64_t(0);
    // The throttled index reader (also owns the current cache directory).
    sandbox_catalog::Cache catalog_cache;
    SandboxGizmoDrag gizmo;
    // Track 1D: 64-object multi-select bitmask (bit i == scene.items[i]),
    // group pivot mode (0 Centroid, 1 Active), and Drop-to-Surface request.
    std::uint64_t multi_select_mask = 0;
    int group_pivot_mode = 0;
    bool drop_to_surface_req = false;
    bool drop_hide_active = false;
    int drop_wait_frames = 0;
    // Last hovered Move axis (-1 none, 0/1/2 world X/Y/Z). Recomputed each
    // frame from the pointer so the highlight tracks the arrows exactly.
    int hover_axis = -1;
    // The selected object's Move arrow tips drawn last frame (screen px) and
    // which of X / Y / Z were on screen (bits).
    ImVec2 axis_tips[3]{};
    unsigned axis_tips_shown = 0;
    // Scene objects header buttons last drawn (tests): 0 Save, 1 Clear.
    ImVec4 header_rects[2]{};
    // The shadow-map budget readout: [0] the Scene list header, [1] the Light
    // inspector's Beam & shadows section (empty when not drawn).
    ImVec4 shadow_rects[2]{};
    // Two-click Clear all confirmation (Kara's pattern); timed out by `now`.
    bool clear_confirm = false;
    double clear_confirm_until = -1;
    // 0 Surface (live depth or map ground), 1 Ground, 2 Distance: what the last
    // resolved drop reticle actually used, for its label.
    int drop_source = 0;
    // The frame the drop reticle / "Drop: ..." pill was last drawn, and whether
    // that was on the foreground list above every UI panel (tests).
    int drop_pill_frame = -1;
    bool drop_pill_foreground = false;
    double last_probe_serial = 0;
    // Rig drawer: the Quick pose groups (Head & spine, Arms, Legs, then the
    // animator's Root as index kQuickRootGroup, drawn first), collapsed by
    // default so the drawer opens calm; at most one is open at a time.
    bool quick_open[4]{};
    // Rig drawer page under the sticky header: 0 Pose, 1 Clips, 2 Cloth.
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
    ImVec4 rig_rects[38]{};
    // Scene inspector key diamonds last drawn (tests): 0 Transform & layers,
    // 1 the light's Beam & shadows header, 2 the Visible row, 3 the light's
    // Softness row (empty when not drawn).
    ImVec4 key_rects[4]{};
    // Pose page: the one open section (0 Quick pose, 1 Hands, 2 Face,
    // 3 Extras, 4 Selected bone, 5 Limb IK, 6 Appearance, -1 none). Opening one closes the
    // others; a bone picked in the viewport opens Selected bone. It opens on
    // Selected bone, so the drawer starts as calm as before.
    int pose_section = 4;
    // Hands: the side the presets and sliders edit (0 Left, 1 Right).
    int hand_side = 1;
    // Hands, face and extras shown while an edit travels to the editor (a
    // slider drag, a preset, a toggle), held until the DLYRIG01 publication
    // agrees or `until` passes; `sent_at` throttles live drags.
    struct DetailEdit {
        std::uint32_t uid = 0;
        std::array<std::int8_t, rig::kDetailCount> value{};
        bool dragging = false;
        int drag_frame = -1;  // the ImGui frame that last drew its sliders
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
        int drag_frame = -1;  // the ImGui frame that last drew its sliders
        double until = -1;
        double sent_at = -1;
    } cloth_edit;
    // Appearance: the character's bodygroups (rebuilt only when its
    // published mesh group names change), its offered hero props, and the
    // mask / held prop shown while a click travels to the editor.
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
        int drag_frame = -1;  // the ImGui frame that last drew its sliders
        double until = -1;
        double sent_at = -1;
    } ik_edit;
    // Viewport diamond under the pointer (rig::Limb, -1 none) and the gizmo
    // axis under it on the selected diamond (-1 none, 0/1/2 model X/Y/Z).
    int ik_hover = -1;
    int ik_hover_axis = -1;
    // A diamond drag: the runtime solves `live` every frame through its IK
    // drag override; one SceneSandboxRigIk is sent on release (Esc restores
    // `start` and sends nothing). The override is held after the release
    // until the publication reflects the commit (or `override_until` passes).
    struct IkGesture {
        bool active = false;
        bool moved_3px = false;
        int limb = -1;
        int axis = -1;  // -1 the free view-plane handle, 0/1/2 a model axis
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
    // Viewport rotate ring under the pointer (0 Pitch, 1 Yaw, 2 Roll, -1 none).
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
        // A calm hint (G on a bone without an IK limb), shown until `hint_until`.
        char hint[128]{};
        double hint_until = -1;
        // The frame the HUD pill / axis guide was last drawn (tests).
        int hud_frame = -1;
        int guide_frame = -1;
        ImVec4 hud_rect{};
    } bone_modal;
    // The character whose bone was last picked by a viewport click while the
    // Rig drawer was shut: there G / R reach that bone; otherwise they keep
    // transforming the whole object.
    std::uint32_t rig_bone_viewport_uid = 0;
    // F8 middle-mouse orbit (pan with Shift) around `pivot`.
    struct Orbit {
        bool active = false;
        bool pending = false;
        bool handoff_sent = false;
        bool pan = false;
        double pivot[3]{};
        ImVec2 last{};
    } orbit;
    // Hold the right mouse button over the open viewport: temporary flight
    // (mouse look, W A S D, E / Space up, Q / Ctrl down, Shift boost, the
    // wheel sets the pace). Ends on release, Escape or any mode change.
    // `speed` is the session pace multiplier the wheel adjusts; `steps` counts
    // the camera steps sent (tests).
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
    // Last prop-tile favorite star rect and catalog id; the rail test clicks it
    // through the same hit test the user does.
    ImVec4 favorite_rect{};
    std::uint32_t favorite_id = ~0u;
    // Calm pro layout disclosures, collapsed by default.
    bool placement_open = false;
    bool beam_open = false;
    bool transform_open = false;
    // Plume / Fog volume inspector: the Aim & direction block.
    bool plume_aim_open = false;
    bool fog_aim_open = false;
    // Keyframable Constraints disclosure (L2-07) in the Object Inspector.
    bool constraints_open = false;
    int constraint_kind = 0;       // 0 Parent, 1 Point, 2 Orient, 3 Aim
    int constraint_target_idx = 0; // index into candidate targets
    int constraint_anchor = 5;     // 0 Origin..5 Hand R (default Hand R for prop handoff)
    bool constraint_maintain = true;
    double constraint_handoff_s = 0.0;
    std::uint32_t constraint_bone_key = 0;
    char constraint_bone_name[64]{};
    // Stage Bone Camera (Unified Studio upper mini-bar Bone tool, tab 2).
    int stage_bone_cam_hero_idx = 0;
    int stage_bone_cam_point = 0; // 0 Eyes, 1 Weapon, 2 Custom bone
    double stage_bone_cam_duration = 3.0;
    bool stage_bone_cam_lock_aim = false;
    float stage_bone_cam_offsets[6]{-95.0f, 0.0f, 12.0f, 0.0f, 0.0f, 0.0f};
    std::uint32_t stage_cam_bone_uid = 0;
    std::uint32_t stage_cam_bone_key = 0;
    char stage_cam_bone_name[64]{};
    // Unified Studio inline Stage Bone Picker popover (Rig Pose, Constraints,
    // Prop Attachment, and Stage Bone Camera).
    enum class BonePickerMode : int {
        None = 0,
        RigPose = 1,
        PropAttach = 2,
        ConstraintAnchor = 3,
        StageBoneCamera = 4,
    };
    struct StageBonePicker {
        BonePickerMode mode = BonePickerMode::None;
        std::uint32_t target_uid = 0;
        unsigned target_scene_idx = 0;
        unsigned slave_scene_idx = 0;
        bool keep_world = true;
        char search[64]{};
        bool common_only = true;
        int region = -1; // -1 All, 0 Head, 1 Torso, 2 Arms, 3 Legs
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
    // Ragdoll pose settle disclosure (L2-14) in the Rig drawer Pose page.
    bool ragdoll_open = false;
    int ragdoll_preset = 0;        // 0 Drop, 1 Forward, 2 Back, 3 Left, 4 Right
    double ragdoll_strength = 260.0;
    // Prop Swap...: the Library's prop grid picks a new stock model for the
    // prop `swap_uid` (row `swap_index`); ~0u / 0 when not swapping.
    unsigned swap_index = ~0u;
    std::uint32_t swap_uid = 0;
    // Pilot a Light (B-05): while non-zero, flying the free camera drives that
    // light's live world position/angles at frame rate and commits on exit.
    std::uint32_t pilot_light_uid = 0;
    unsigned pilot_light_index = ~0u;
    float pilot_light_scale = 1.0f;
    // The viewport camera's position this frame (the Rig drawer's Look at
    // target "From camera").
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
    // Rig drawer of a placed character: region filter (rig::Region;
    // Region::Count is "All", the main control bones), the picked bone key and
    // the viewport bone dots (click one to pick it).
    int rig_region = int(rig::Region::Count);
    std::uint32_t rig_bone_key = 0;
    // Show bones: every opening of the Rig drawer turns it on; its toggle there
    // then also decides whether the Scene page shows the dots and rings.
    // `rig_drawer_seen` is the Rig drawer's open state on the last frame.
    bool rig_show_bone = true;
    bool rig_drawer_seen = false;
    // Bone dot under the pointer (skeleton index, -1 none) for the hover pill.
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
    // Rig drawer Clips page: the selected character's clip browser.
    struct Clips {
        char search[96]{};
        // 0 All, 1 Favorites, 2.. scene_sandbox_runtime::kClipCategoryLabels.
        int category = 0;
        bool shared = false;  // All heroes & shared
        // The catalog in view and its filtered rows (indices into rows), rebuilt
        // only when the query, the favorites or the catalog changed.
        std::shared_ptr<const scene_sandbox_runtime::ClipCatalog> catalog;
        std::vector<std::uint32_t> visible;
        std::string visible_key;
        const void* visible_catalog = nullptr;
        unsigned visible_favorites = ~0u;
        int counts[2 + scene_sandbox_runtime::kClipCategoryCount]{};
        std::vector<std::string> category_labels;
        // Keyboard row (index into `visible`, -1 none) and whether Up / Down
        // own the preview until the pointer moves again.
        int cursor = -1;
        bool keyboard = false;
        bool scroll_to_cursor = false;
        // Pointer hover: the row under it and since when (the preview starts
        // after kHoverDelay so sweeping across the list stays calm).
        std::uint32_t hover_id = 0;
        double hover_since = 0;
        // The live preview handed to the runtime (0 none) and the ImGui frame
        // the list last drew: a list that is not drawn ends its preview.
        std::uint32_t preview_uid = 0, preview_id = 0;
        float preview_time = -1;
        int list_frame = -1;
        // Favorite clip ids, persisted as clip_favorites.txt next to the prop
        // favorites (user_favorites.json) in the scene cache folder.
        std::set<std::uint32_t> favorites;
        std::string favorites_dir;
        unsigned favorites_revision = 0;
        // Optimistic apply until the DLYRIG01 publication shows the clip.
        std::uint32_t pending_uid = 0, pending_id = 0;
        double pending_until = -1;
        // Scrub drag: the held frame previews at `scrub_time`; the release
        // commits it paused and the preview holds until the publication
        // reflects it (or `scrub_until`).
        bool scrubbing = false;
        float scrub_time = 0;
        double scrub_until = -1;
        std::uint32_t scrub_uid = 0, scrub_id = 0;
        // Name cache for the header and the mini controls.
        std::uint32_t name_id = 0;
        std::string name;
        // Freeze to pose: the runtime solves the shown frame, then the overrides
        // stream one bone per editor event; Python commits one undo step.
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
        // First row, its star and the Freeze button last drawn, for the rail
        // regression (clicked through the same hit tests the user hits).
        ImVec4 first_row_rect{}, first_star_rect{}, list_rect{}, chain_rect{};
    } clips;
    // The floating Browse clips popup (Rig drawer Clips page > Browse clips...):
    // scope and category tree, the virtualized list with status badges and a
    // live stick-figure preview of the focused clip. Its own playback clock
    // drives both the stick figure and the in-game preview; nothing commits
    // until Apply or Freeze to pose.
    struct ClipPopup {
        bool open = false;
        std::uint32_t uid = 0;  // the character it browses
        // Opened by the Anim dock's + Add Clip: it stays while the dock shows
        // Anim, with or without the Rig drawer.
        bool from_dock = false;
        // Window rect (screen px, whole pixels); placed on first draw.
        bool placed = false;
        float placed_scale = 0;
        float x = 0, y = 0, w = 0, h = 0;
        // The title bar's 3D Preview toggle (off by default, kept for the
        // session): on widens the popup by the stick-figure column, and
        // preview_shift is how far left that pushed it to stay on screen
        // (turning it off moves it back).
        bool preview_open = false;
        float preview_shift = 0;
        // 1 move (title bar), 2 resize (corner grip), 3 orbit (canvas).
        int gesture = 0;
        // Facets: scope, favorites, category (clip_browse category facet in
        // display order) and status (clip_browse badge facet).
        bool shared = false;
        bool favorites = false;
        int category = 0;
        int badge = 0;
        char search[96]{};
        std::shared_ptr<const scene_sandbox_runtime::ClipCatalog> catalog;
        // The shared catalog's size once one was seen for this model.
        std::string all_model;
        std::size_t all_count = 0;
        clip_browse::Filtered filtered;
        std::string filter_key;
        const void* filter_catalog = nullptr;
        unsigned filter_favorites = ~0u;
        // Selection: the row the keyboard and Apply act on (index into
        // `filtered.visible`, -1 none) and its clip id (kept across filters).
        int cursor = -1;
        std::uint32_t selected = 0;
        bool scroll_to_cursor = false;
        // Hover: the row under the pointer and since when; a row hovered for
        // kClipHoverDelay becomes the focus.
        std::uint32_t hover_id = 0;
        double hover_since = 0;
        // The clip previewed now (stick figure and in game) and why:
        // 0 none, 1 hover, 2 selection, 3 the committed clip.
        std::uint32_t focus = 0;
        int focus_source = 0;
        // A Freeze to pose sent from here: once it lands the selection ends,
        // so the frozen pose shows instead of a preview over it.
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
        // Stick figure: orbit, the silhouette of the character's skeleton and
        // its framing radius, the last sampled frame.
        clip_browse::Orbit orbit;
        clip_browse::StickRig stick;
        const void* stick_info = nullptr;
        std::uint32_t stick_uid = 0;
        float radius = 0;
        float height = 0;
        scene_sandbox_runtime::ClipPose pose;
        std::uint32_t pose_id = 0;
        int pose_state = -1;  // -1 none, else scene_sandbox_runtime::ClipPoseState
        clip_browse::Projected projected;
        double sample_ms = 0;
        // What was handed to the runtime as the live preview (0 none).
        std::uint32_t preview_uid = 0, preview_id = 0;
        float preview_time = -1;
        int preview_in_place = -1;
        // The ImGui frame the popup last drew; one not drawn closes it (Classic).
        int frame = -1;
        // True while embedded inside Unified Studio's Right Rig card so transient
        // flight/playback/Alt-Tab cancels only pause live preview instead of closing.
        bool embedded = false;
        // When the popup's own Escape closed it: the editor's Escape that
        // follows must not also close the drawers.
        double escape_at = -1;
        // Rects last drawn (tests click through the same hit tests).
        ImVec4 rect{}, title_rect{}, close_rect{}, list_rect{}, first_row_rect{},
            first_star_rect{}, canvas_rect{}, search_rect{}, resize_rect{}, chain_rect{},
            preview_rect{}, deck_rect{};
        ImVec4 scope_rect[2]{}, favorites_rect{}, category_rect[clip_browse::kCategoryFacets]{},
            badge_rect[clip_browse::kBadgeFacets]{};
    } clip_popup;

    // Browse FX: the stock particle effects of vpk_particles.idx, opened by
    // the Anim dock's + FX pill and the Effects drawer's Browse FX... A row
    // click adds the effect at the playhead (SceneAnimFxAdd), on the selected
    // object or in the world in front of the camera; Shift keeps it open.
    struct FxBrowser {
        bool open = false;
        bool placed = false;
        float x = 0, y = 0, w = 0, h = 0, placed_scale = 0;
        // The ImGui frame it opened on (focuses the search once).
        int opened_frame = -1;
        char query[64]{};
        int filter = 0;  // sandbox_catalog::particles::kFilters
        std::string dir;
        sandbox_catalog::particles::ParticleCache cache;
        // Filtered row ids, rebuilt only when the query, pill or index changed.
        std::vector<std::uint32_t> rows;
        std::string rows_query;
        int rows_filter = -1;
        std::uint64_t rows_generation = ~std::uint64_t(0);
        bool scroll_reset = false;
        // True while this popup owns the isolated 3D hover preview handle.
        bool preview_active = false;
        // A star clicked since the index last reloaded: shown at once while
        // the desktop rewrites vpk_particles.idx (dropped on the reload or
        // after a few seconds).
        struct PendingFavorite {
            std::uint32_t id = 0;
            bool favorite = false;
            double until = 0;
        };
        std::vector<PendingFavorite> pending_favorites;
        double pending_poll_at = 0;
        // Rects last drawn (tests click through the same hit tests).
        ImVec4 rect{}, close_rect{}, search_rect{}, list_rect{}, first_row_rect{};
        ImVec4 first_star_rect{};
        ImVec4 filter_rect[sandbox_catalog::particles::kFilterCount]{};
    } fx_browser;

    // + Chain's default crossfade (the Anim dock's Blend field, 0..1 s;
    // anim::kChainBlendDefault). Browse clips and the Clips page chain with it.
    float chain_blend = 0.15f;
    // In-Game Settings modal (Ctrl+,): 3D gizmo/ring size multiplier (0.5..2.0),
    // skeleton bone dot / IK diamond size multiplier (0.5..2.0), constant
    // screen-space sizing toggle (default OFF so gizmos scale naturally in 3D),
    // and Blender Rigify-style 3D Shape Rig bone controls (default OFF).
    float gizmo_scale = 1.0f;
    float bone_dot_scale = 1.0f;
    bool gizmo_constant_screen = false;
    bool rig_shape_controls = false;
    std::string viewport_settings_dir;
    bool pose_section_scroll_reset = false;

    // Optimistic flags state for Visible / Cast shadows / Include in Players /
    // Volumetric fog toggles so clicks never flicker back for a few frames
    // while waiting for the Python desktop snapshot to round-trip.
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

    bool busy() const noexcept {
        return drag_active || gizmo.active || ring.active || ik_drag.active || fly.active ||
               bone_modal.active;
    }
};
// A slider drag flag set by a section that is no longer drawn (its section or
// drawer closed mid-drag) would hold the shown value off the publication
// forever; it lapses once a frame passes without the sliders.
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
// Drop every drawer slider drag (Escape, a cancelled interaction).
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
// The Limb IK block the Rig drawer and the viewport diamonds show for the
// character `uid`: the published pose, or an edit still travelling to the
// editor (held until the publication agrees or the edit's `until` passes).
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
    // Stage view tool bits (shared with dolly_sandbox_scene_ui.cpp via bar_hidden_mask):
    kPartVTools = 20,
    kPartVNav = 21,
    kPartVBall = 22,
    // Anim tab parts (Kara HANDOFF_UI.md #16 / index.html PARTS):
    kPartAnimAdd = 23,
    kPartAnimRec = 24,
    kPartAnimTools = 25,
    kPartAnimBlend = 26,
    kPartAnimOverlays = 27,
    // Curves tab parts (Kara HANDOFF_UI.md #16 / index.html PARTS):
    kPartCurveSource = 28,
    kPartCurveNorm = 29,
    kPartCurveFit = 30,
    kPartCurveEase = 31,
    kPartCurveUndo = 32,
    kPartCount = 33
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
    bool rotation = false, visibility = false, overrides = false, encoder = false;
    // Stage Export: the take's camera and reference audio files (collapsed by default).
    bool export_files = false;
    // Camera drawer disclosures (collapsed by default, so the drawer keeps its
    // height until one is opened) and the opacity Viewport guides remembers
    // while the guide is hidden.
    bool viewport_guides = false, cinematography = false, camera_rig = false;
    int camera_rig_type = 0; // 0=Off, 1=Rail, 2=Crane, 3=Orbit, 4=Tripod
    int camera_rig_ease = 1; // 0=Linear, 1=Ease In-Out, 2=Ease In, 3=Ease Out
    double camera_rig_duration = 4.0, camera_rig_radius = 220.0;
    double camera_rig_sweep = 360.0, camera_rig_lift = 0.0;
    int camera_rig_samples = 24;
    std::uint32_t guide_opacity = 75;
    bool weather_timing = false, weather_haze = false, lens_detail = false; // Scene drawer disclosures
    // Look: Replay's closed Post-processing section and the Post-FX secondary disclosures.
    bool post_fx = false, post_fx_halation_more = false, post_fx_flare_more = false;
    // Wave 2 collapsed disclosures & local UI state (zero resting height impact).
    bool cam_guard_open = false, cam_mods_open = false, cam_cut_attach_open = false;
    bool cam_more_open = false, look_more_open = false;
    bool shader_curves_open = false;
    int pose_lib_mask = 0;       // 0 Full, 1 Upper, 2 Face, 3 Hands (L2-09)
    int shader_curve_preset = 0; // 0 Exposure, 1 BloomIntensity, 2 DOF_Blur (XG-L3-03)
    int shader_curve_cat = 0;    // 0 All, 1 Color, 2 Bloom, 3 DOF
    char shader_curve_search[48]{};
    int cut_attach_role = 0;     // 0 Off, 1 Selected, 2 Victim, 3 Killer, 4 Hero slot (L1-08)
    int cut_attach_point = 0;    // 0 Eyes, 1 Weapon, 2 Bone
    // Default easing for newly captured Move keys from the Anim timeline and
    // left-panel diamonds (0 = Linear, 1 = Smooth). Pose keys stay Smooth.
    std::uint8_t anim_default_move_easing = 0;
    bool cut_attach_lock = false;
    // Weather drawer accordion (-1 all collapsed, 0 Wind, 1 Precipitation, 2 Ground and haze,
    // 3 Sky and fog, 4 Lens), matching the Rig drawer's SectionDisclosure rhythm.
    // Weather drawer segmented page (0 Conditions, 1 Sky and fog, 2 Ground and lens, 3 Particles).
    int weather_tab = 0;
    int weather_section = -1;
    // FX drawer selected effect hash for the 265x354 Preview panel.
    std::uint64_t fx_selected_hash = 0;
    bool lens_open = false; // Weather: Lens folded shut by default so the footer stays visible
    // Weather: Sky and fog folded shut by default (same 1080p budget as Lens). The fog
    // colour picker shows its own value while a drag is committed at a bounded rate.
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
    // Stage sticky Rig character UID: stays on last posed hero across empty clicks / prop picks.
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
    bool customise_open = false;
    bool shortcuts_open = false;
    int customise_preset = 0; // 0 Full, 1 Minimal, 2 Mine
    std::uint64_t bar_hidden_mask = 0;
    std::uint64_t bar_mine_mask = 0;
    int customise_hover_part = -1;
    bool jump_early_3s = true;
    std::uint32_t jump_filter_mask = 0x7u; // bit0=Marks, bit1=Kills, bit2=Deaths, bit3=Fights
    bool bar_resume_dismissed = false;
    int anim_clip_tool = 0; // 0 Select (V), 1 Split (B), 2 Slip (Y), 3 Stretch (X), 4 Hand (H)
    ImVec2 custom_panel_offset{};
    ImVec2 keys_panel_offset{};
    std::map<std::uint64_t, int> anim_clip_tint; // key=(uid<<32)|clip_idx -> 0..8 swatch
    std::map<std::uint32_t, bool> anim_row_locked;
    // Stage view overlays & tool strip state (Kara prototype).
    bool stage_floor_grid = true;
    bool stage_look_cam = false;
    bool stage_vtools_custom_pos = false;
    bool stage_vnav_custom_pos = false;
    ImVec2 stage_vtools_pos{};
    ImVec2 stage_vnav_pos{};
    bool stage_vtools_dragging = false;
    bool stage_vnav_dragging = false;
    ImVec2 stage_strip_grab{};
    // Floor View Ring (#ball) & #vnav zoom/pan interactive drag state.
    bool stage_ball_dragging = false;
    bool stage_ball_moved = false;
    ImVec2 stage_ball_start{};
    int stage_ball_hover_face = -1;
    bool stage_vnav_zoom_dragging = false;
    bool stage_vnav_pan_dragging = false;
    ImVec2 stage_vnav_drag_last{};
    float stage_tools_alpha = 0.f;
    // Analytical harmonic spring supporting underdamped (zeta < 1), critically damped
    // (zeta == 1), and overdamped (zeta > 1), plus kick() impulse and optional wall clamp.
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
        // Kara motion.js kick(): pushes toward target up to frac*omega*d without
        // stacking excess speed on top of existing velocity in the same direction.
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
                // Strict zero-overshoot guard for critical damping when clamp is set.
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
    static constexpr unsigned kTabs = 15;
    // Analytical springs for Replay/Stage drawers, hover, press scale, measured
    // content height, scrollbar gutter, short-window/solo wave slide-out, and
    // drag-reorder slot glides.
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
    // Kara rail.js topOpen() on the Replay top rail, room first and then the drawer:
    // 0 idle, 1 waiting for the drawer it replaces to go up (inWait), 2 room made and
    // waiting OUT_SEEN, 3 shown (slides down), 4 slid up with its room kept for inWait.
    unsigned char top_phase[kTabs]{};
    bool top_room[kTabs]{};       // the slot is as wide as its drawer
    bool top_handover[kTabs]{};   // its room goes to the drawer that replaces it
    bool top_was_selected[kTabs]{};
    float pill_out[kTabs]{};      // 0 = the pill shows, 1 = gone under its open drawer
    // The Camera viewport (PiP) opening on the 'fade' token (scale 0.97 -> 1).
    Spring pip_fade;
    bool pip_shown = false;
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
    // Stage floating #vtools / #vnav critically-damped settle springs (MV.settle K = 20).
    Spring stage_vtools_x, stage_vtools_y;
    Spring stage_vnav_x, stage_vnav_y;
    // Pending tab to open automatically once a Replay <-> Stage mode switch completes.
    int pending_open_tab = -1;
    // Debounce single-frame transient state.busy so clicking controls never blinks 45% alpha.
    double busy_since = 0.0;
    // Studio card heights (A3): critically-damped springs per card slot (0..2).
    Spring studio_card_spring[3];
    // Fast-in / slow-out icon ink fade channel for rail buttons (A4).
    float icon_hover[kTabs]{};
    // Replay <-> Stage layout switch state machine:
    // 0 Idle, 1 ClosingDrawers, 2 SlidingOut, 3 SlidingIn.
    struct ModeSwitch {
        int phase = 0;
        int target_mode = 0;
        Spring slide; // 0 = on screen, 1 = slid past edge (aims 1 + 32/90 on exit)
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
        int mode = 0;         // 0 = Replay top rail, 1 = Stage side edge
        int origin_group = 0; // 0 = left, 1 = right
        int current_group = 0;
        ImVec2 press_mouse{};
        float origin_axis = 0.f;
        float grab_offset = 0.f;
        float current_pos = 0.f;
        float raw_pos = 0.f;
        float velocity = 0.f;
        Spring slack; // A18: decays threshold travel to 0 (omega 90)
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
        // A7: linear fit / span over last 100 ms; 0 if idle > 60 ms (motion.js:409).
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
// Rig drawer Clips page, every frame before the rail (and with `cancel` on
// Escape): ends a preview whose list is no longer drawn and streams a solved
// Freeze to pose (dolly_rail_drawers.cpp).
void clip_browser_frame(RailDesignState& d, bool cancel = false) noexcept;
// Close the Browse clips popup and end its live preview. Never calls ImGui, so
// it is safe from a cancel with no ImGui context (dolly_clip_popup.cpp).
void clip_popup_close(RailDesignState& d) noexcept;
// Pause the Browse clips live 3D preview & scrub without closing an embedded
// Studio Clip Browser across transient Alt-Tab, flight, or playback transitions.
void clip_popup_pause_preview(RailDesignState& d) noexcept;
// Persist In-Game Settings (Viewport gizmos & Shape Rig toggle) in the scene cache dir.
void viewport_settings_load(SandboxUiState& sandbox, const std::string& dir);
void viewport_settings_save(const SandboxUiState& sandbox);
}
