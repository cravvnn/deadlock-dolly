#pragma once
// Fail-closed build-6883 SceneSystem_002 / ResourceSystem013 / MeshSystem001
// runtime for the Scene sandbox.
//
// Threads:
//   * the bridge worker verifies the reviewed modules and publishes the last
//     accepted DLYSCN01 block with submit_desired();
//   * the game's producer hook calls observe_scene_world() with the live
//     CSceneWorld* from the captured CSceneObject;
//   * the game/render thread calls tick_on_game_thread() at the same safe point
//     as prop_runtime::tick() / confetti::on_frame();
//   * one background worker builds CResourceName objects and blocks on model
//     loads, so BlockingLoadResourceByName never runs in a frame;
//   * a MinHook detour on CSceneWorld::Destroy drops every Dolly-owned handle
//     before the world is freed.
//
// Every engine entry point is gated on the exact build-6883 image sizes, vtable
// pointers and reviewed slot RVAs. When any check fails the runtime does
// nothing: no allocation, no engine call and no hook.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "dolly_anim_timeline.hpp"
#include "dolly_stage_constraints.hpp"
#include "dolly_rig_face_pins.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_speed_curve.hpp"

namespace dolly::clip_service {
struct Shape;
}

namespace dolly::scene_sandbox_runtime {

enum class Error : std::uint32_t {
    None = 0,
    MissingModule = 1,
    ModuleMismatch = 2,
    InterfaceUnavailable = 3,
    CreateFailed = 4,
    ModelFailed = 5,
    LoaderThreadFailed = 6,
    WorldStale = 7,
    ConfigRejected = 8,
    HookFailed = 9,
};

struct SceneSandboxRuntimeStatus {
    std::uint32_t available = 0;
    std::uint32_t world_ready = 0;
    std::uint32_t spawned_props = 0;
    std::uint32_t spawned_lights = 0;
    std::uint32_t loading_models = 0;
    std::uint32_t failed_models = 0;
    std::uint32_t pending_items = 0;
    std::uint32_t rejected_rows = 0;
    std::uint32_t world_generation = 0;
    std::uint32_t last_error = 0;
    std::uint32_t ticks = 0;
    std::uint32_t model_cache_entries = 0;
    std::uint32_t last_owner_handle = scene_sandbox::kNoOwner;
    std::uint64_t world_ptr = 0;
    std::uint32_t rigged_characters = 0;
    std::uint32_t drop_shadows = 0;
    std::uint32_t mesh_masks = 0;
    std::uint32_t attached_props = 0;
    std::uint32_t drag_preview = 0;
    std::uint32_t drag_preview_posed = 0;
};

struct RigInfo {
    std::uint32_t uid = 0;
    std::vector<std::string> names;
    std::vector<rig::BoneClass> classes;
    std::vector<std::int16_t> parents;
    std::vector<float> world_origins;
    std::vector<float> frames;
    std::vector<char> constrained;
    std::uint32_t control_mask = 0;
    bool idle_available = false;
    rig::Preset preset = rig::kPosed;
    // A playing clip that moves the legs owned them on the last solve: leg IK
    // (Pin feet, the leg handles) and the pelvis lock that comes with it were
    // bypassed, so the drawer and viewport keep those controls inactive.
    bool clip_driving_legs = false;
    std::shared_ptr<const clip_service::Shape> clip_shape;
    std::uint32_t cloth_pieces[4]{};
    std::uint32_t cloth_nodes = 0;
    bool cloth_live = false;
    std::uint32_t detail_features = 0;
    bool looking = false;
    // Limb IK (dolly_rig_ik.hpp). `ik_mask`: bit per rig::Limb with a whole
    // chain (the drawer shows only those pills; no bit hides the section).
    // `ik_fk_end` / `ik_natural_roll`: each limb's hand or ankle in model space
    // as the FK pose (with the pelvis offset) places it and the roll that keeps
    // its bend, so turning a limb on starts exactly where it is. `ik_end`: the
    // solved end effectors; `ik_solved` the limbs the IK moved; `ik_bake` the
    // bone overrides that keep a solved limb's pose once its IK is turned off.
    std::uint32_t ik_mask = 0;
    std::uint32_t ik_solved = 0;
    float ik_fk_end[rig::kLimbCount][3]{};
    float ik_natural_roll[rig::kLimbCount]{};
    float ik_end[rig::kLimbCount][3]{};
    float ik_elbow[rig::kLimbCount][3]{};
    float ik_pole_dir[rig::kLimbCount][3]{};
    float ik_limb_length[rig::kLimbCount]{};
    std::vector<rig::BoneOverride> ik_bake[rig::kLimbCount];
    rig::FacePinFrame face_pins{};
    float root_position[3]{};
    rig::Quat root_rotation{};
    float root_scale = 1.0f;
    // The placed object's own transform on the last solve, before the
    // animator's Root: consumers that re-seat a solved bone on the object's
    // shown transform (Cinema Look-At / Rack Focus, Stage FX anchors) rebase
    // against it so the Root's offset and turn are kept, not cancelled.
    float object_position[3]{};
    rig::Quat object_rotation{0.0f, 0.0f, 0.0f, 1.0f};
    bool mesh_supported = false;
    bool mesh_loaded = false;
    std::vector<std::string> mesh_groups;
    std::uint64_t mesh_default = ~0ull;
    std::uint64_t mesh_mask = ~0ull;
    // World frame of each attach point (rig::AttachPoint) on the last solve,
    // bit per point that resolved: the viewport gizmo edits an attached
    // prop's offset in this frame.
    rig::BoneTransform attach_frames[rig::kAttachPointCount]{};
    std::uint32_t attach_valid = 0;
    rig::BoneTransform muzzle_frames[3]{};
    std::uint32_t muzzle_valid = 0;
    std::uint32_t muzzle_authored = 0;
    std::vector<rig::BoneTransform> bone_frames;
    std::vector<rig::Quat> body_frames;
    float root_motion_world[3]{0, 0, 0};
    bool has_root_motion_offset = false;
};

void submit_desired(const SceneSandboxConfig& config) noexcept;
// Bridge worker: the editor's last accepted DLYRIG01 pose block. Rigged rows
// with no entry rest in their bind pose.
void submit_pose(const rig::PoseConfig& config) noexcept;

std::shared_ptr<const RigInfo> rig_info(std::uint32_t uid) noexcept;

// Bridge worker: verify modules, start the loader and install the teardown
// hook. Idempotent; safe to retry while a module has not loaded yet.
bool initialize(std::uintptr_t client_base) noexcept;
bool available() noexcept;

// Producer hook (game/render thread): lock-free world capture. Does nothing
// when the observed world has not changed.
void observe_scene_world(void*) noexcept;

// Optional target entity handle written at [obj + 0xD8] for rows with the
// include_in_players flag. The default 0xFFFFFFFF keeps every spawned object
// out of the Players matte.
void set_player_handle(std::uint32_t handle) noexcept;

void tick_on_game_thread() noexcept;

void set_drag_override(std::uint32_t uid, const float position[3], const float angles[3],
                       float scale) noexcept;
void clear_drag_override() noexcept;

// Overlay thread: the live angles of one bone the user is turning with a
// viewport rotate ring. tick_on_game_thread() re-solves that character with
// these angles in place of its published override on every frame of the drag,
// so the posed mesh, held weapons and its grounded drop shadow follow the ring
// without a DLYRIG01 round trip. Clearing returns to the published pose. Both
// calls are thread-safe and cheap; a uid that is not live does nothing.
void set_bone_drag_override(std::uint32_t uid, std::uint32_t key, const float angles[3]) noexcept;
void clear_bone_drag_override() noexcept;

// Overlay thread: the live model-space target (and roll) of one IK limb the
// user is dragging by its viewport handle. tick_on_game_thread() re-solves that
// character with the limb on at this target every frame of the drag, with no
// editor action and no DLYRIG01 round trip; the release sends one action 177.
// Clearing returns to the published pose (Esc, a cancel, the world stopping).
void set_ik_drag_override(std::uint32_t uid, rig::Limb limb, const float target[3],
                          float roll) noexcept;
void set_ik_pole_drag_override(std::uint32_t uid, rig::Limb limb, const float pole[3]) noexcept;
void set_ik_pelvis_drag_override(std::uint32_t uid, float pelvis_z) noexcept;
void clear_ik_drag_override() noexcept;
void set_face_drag_override(std::uint32_t uid,
                            const std::array<std::int8_t, rig::kDetailCount>& details) noexcept;
void clear_face_drag_override() noexcept;
std::uint64_t live_drag_fingerprint() noexcept;

void set_drag_preview(const char* model_path, bool is_character, const float position[3],
                      const float angles[3], float scale) noexcept;
void hold_drag_preview_for_handoff() noexcept;
void clear_drag_preview() noexcept;

inline constexpr unsigned kClipCategoryCount = 7;
inline constexpr const char* kClipCategoryLabels[kClipCategoryCount] = {
    "Idle", "Move", "Combat", "Ability", "Melee", "Hideout / UI", "Other"};

struct ClipRow {
    std::uint32_t id = 0;       // vnmclip::clip_id of `path` (the DLYRIG01 clip id)
    std::uint8_t category = 6;
    bool additive = false;
    bool additive_only = false;
    bool looping = false;
    bool own = true;
    std::uint32_t frames = 0;
    float duration = 0.0f;
    std::string name;
    std::string owner;
    std::string path;
    std::string haystack;
};
struct ClipCatalog {
    std::string model;
    bool shared = false;
    bool ready = false;
    bool failed = false;
    std::string error;
    std::uint32_t own_count = 0;
    double build_ms = 0.0;
    std::vector<ClipRow> rows;
};
std::shared_ptr<const ClipCatalog> clip_catalog(const char* model, bool shared,
                                                const char* vpk_hint = nullptr) noexcept;

// Overlay thread: live clip preview of one character, with no wire round trip
// and no editor action. `uid` plays clip `id` on top of its published pose:
// from its start and looping at the frame rate (`time` < 0, a hover), or held
// at exactly `time` seconds (a scrub drag, or the Browse clips popup's own
// clock). `in_place` 0 / 1 overrides the committed clip's In place for the
// preview; -1 keeps it. Clearing returns to the published pose (its committed
// clip, or the base). Thread-safe, guarded like the bone drag override.
void set_clip_preview(std::uint32_t uid, std::uint32_t id, float time = -1.0f,
                      int in_place = -1) noexcept;
void clear_clip_preview() noexcept;

struct ClipStatus {
    std::uint32_t uid = 0;
    std::uint32_t clip_id = 0;
    bool preview = false;
    bool loading = false;
    bool failed = false;
    bool retargeted = false;
    float time = 0.0f;
    float duration = 0.0f;
    std::uint32_t frames = 0;
    std::uint32_t matched = 0;
    bool has_root_motion = false;
};
bool clip_status(std::uint32_t uid, ClipStatus& out) noexcept;
int clip_seamless_state(std::uint32_t clip_id) noexcept;
struct ClipMotionInfo {
    int state = -1;
    float speed = 0.0f;
    bool default_tie = false;
};
ClipMotionInfo clip_motion_info(std::uint32_t clip_id) noexcept;
int clip_root_motion_state(std::uint32_t clip_id) noexcept;

enum class ClipPoseState : std::uint8_t { Loading = 0, Ready, Failed };
struct ClipPose {
    std::vector<float> positions;
    float time = 0.0f;
    float duration = 0.0f;
    std::uint32_t frames = 0;
    std::uint32_t matched = 0;
    std::uint32_t bones = 0;
    bool retargeted = false;
};
ClipPoseState sample_clip_pose(std::uint32_t uid, std::uint32_t id, double time, bool loop,
                               bool in_place, ClipPose& out) noexcept;

void reset_cloth(std::uint32_t uid) noexcept;

void request_clip_freeze(std::uint32_t uid) noexcept;
bool take_clip_freeze(std::uint32_t uid, std::vector<rig::BoneOverride>& out) noexcept;

void set_session_clock(double replay_time, bool moving) noexcept;
void set_stage_timescale(double speed) noexcept;
double stage_timescale() noexcept;
// Game thread (the main view hook): the world position the main view
// renders from this frame. Characters with Look at camera re-solve toward it
// whenever it moves; a camera not published for a moment counts as unknown.
void set_view_camera(const double position[3], const double angles[3] = nullptr) noexcept;
// View thread: active Look-At / rack-focus target uids (0 = none). Targeted
// characters bypass the 15 Hz RigInfo publish throttle so bone tracking stays
// smooth at full frame rate during clips and cloth drapes.
void set_cinema_targets(std::uint32_t look_at_uid, std::uint32_t focus_uid) noexcept;
inline constexpr std::size_t kFxTargetCount = 32;
void set_fx_targets(const std::uint32_t* uids, std::size_t count) noexcept;

// ----- Animation timeline (the bottom dock's Anim mode) ----------------------------
// Bridge worker: the editor's last accepted DLYANM01 timeline (null or empty
// stops every timeline track; the published poses and transforms return).
void submit_timeline(std::shared_ptr<const anim::Timeline> timeline) noexcept;
// Bridge worker: the editor's last accepted DLYCON01 Stage constraints block
// (null or empty clears constraints). Evaluated right after Anim moves.
void submit_constraints(std::shared_ptr<const stage_constraints::Config> constraints) noexcept;
// Bridge worker: the shot's speed curve from the last accepted DLYTME01 block
// (gain 1; null or empty: constant speed). The Stage Anim dock's Play follows
// it; a moving replay, a scrub and a playing camera shot are unchanged.
void submit_speed_curve(std::shared_ptr<const speed_curve::Map> map) noexcept;
void set_shot_clock(double shot_time) noexcept;
// Overlay thread: the dock's own transport and a live playhead scrub
// (AnimScrubOverride: no editor action and no wire round trip while it
// drags; the release commits the playhead once). Paused in the editor, the
// timeline plays on the wall clock while `playing` and loops by its Loop.
// Play at the end of a timeline that does not loop starts again from 0: the
// game thread rewinds before its next step, so no tick shows the end twice.
void set_anim_playing(bool playing) noexcept;
void set_anim_loop_range(bool active, double start, double end) noexcept;
void set_anim_scrub(double time, double duration_override = 0.0,
                    bool fx_active = true) noexcept;
void clear_anim_scrub() noexcept;
void clear_anim_overrides() noexcept;
struct AnimClock {
    bool active = false;
    bool running = false;
    double time = 0.0;
    bool playing = false;
    bool scrubbing = false;
    bool fx_active = false;
    bool shot = false;
    bool replay = false;
    bool loop = true;
    float duration = anim::kDurationDefault;
    std::uint32_t sequence = 0;
};
AnimClock anim_clock() noexcept;

struct OnionGhost {
    bool valid = false;
    std::uint8_t source = 0;
    std::uint32_t key = 0;
    float time = 0.0f;
    std::vector<float> origins;
};
struct OnionSkinSnapshot {
    std::uint32_t uid = 0;
    std::vector<std::uint16_t> links;
    OnionGhost previous, next;
};
void set_onion_skin_target(std::uint32_t uid) noexcept;
std::shared_ptr<const OnionSkinSnapshot> onion_skin() noexcept;

// Bridge worker / session release: delete every owned object through the scene
// system, release cached model references, join the loader and remove the hook.
void shutdown() noexcept;

SceneSandboxRuntimeStatus status() noexcept;
// Copies the last error text into `dst` (always terminated) under the
// writer's lock; returns its length.
std::size_t copy_last_error(char* dst, std::size_t cap) noexcept;

}

namespace dolly {
using SceneSandboxRuntimeStatus = scene_sandbox_runtime::SceneSandboxRuntimeStatus;
}
