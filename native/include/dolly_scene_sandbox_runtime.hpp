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
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_speed_curve.hpp"

namespace dolly::clip_service {
struct Shape;
}

namespace dolly::scene_sandbox_runtime {

// `last_error` values. 0 means none.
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

// Read-only diagnostics for the overlay UI and the tests.
struct SceneSandboxRuntimeStatus {
    std::uint32_t available = 0;   // every build-6883 module check passed
    std::uint32_t world_ready = 0;
    std::uint32_t spawned_props = 0;
    std::uint32_t spawned_lights = 0;
    std::uint32_t loading_models = 0;
    std::uint32_t failed_models = 0;
    std::uint32_t pending_items = 0;
    std::uint32_t rejected_rows = 0;
    std::uint32_t world_generation = 0;
    std::uint32_t last_error = 0;  // Error
    std::uint32_t ticks = 0;
    std::uint32_t model_cache_entries = 0;
    std::uint32_t last_owner_handle = scene_sandbox::kNoOwner;
    std::uint64_t world_ptr = 0;
    // Rig rows spawned as live posable CSceneAnimatableObjects.
    std::uint32_t rigged_characters = 0;
    // Live Citadel drop-shadow decals (visible shadow-casting props on a
    // reviewed client).
    std::uint32_t drop_shadows = 0;
    // Bodygroup toggles are live (the reviewed mesh group mask layout).
    std::uint32_t mesh_masks = 0;
    // Props riding on a character bone this tick.
    std::uint32_t attached_props = 0;
    // Scene drawer tile drag: 1 while the preview model is live in the
    // world, and 1 when it shows a character's idle pose on its palette.
    std::uint32_t drag_preview = 0;
    std::uint32_t drag_preview_posed = 0;
};

// Overlay thread: what the runtime learned about one live rigged row, for the
// Pose / Rig drawer and the viewport bone indicator. Published on the game
// thread after a successful animatable spawn and after every pose write.
struct RigInfo {
    std::uint32_t uid = 0;
    std::vector<std::string> names;
    std::vector<rig::BoneClass> classes;
    std::vector<std::int16_t> parents;
    // Last written world-space bone origins (x, y, z per bone).
    std::vector<float> world_origins;
    // World override frame of every bone (x, y, z, w per bone): the rotation
    // the viewport rotate rings turn about (rig::bone_frames). Empty when the
    // frames could not be solved; the rings then use the character's own axes.
    std::vector<float> frames;
    // Per bone: 1 when a model constraint drives it (a twist or helper bone
    // following its driver); empty until the constraints are loaded.
    std::vector<char> constrained;
    // Which quick controls this skeleton can drive (bit per rig::Control).
    std::uint32_t control_mask = 0;
    // The model has a bundled idle preset that fits this skeleton, and the
    // drawer's mode on the last solve: Bind while it previewed the raw rest
    // rig (no handles to drag), else Posed (rig::kPosed), whose base is the
    // idle preset only when `idle_available`.
    bool idle_available = false;
    rig::Preset preset = rig::kPosed;
    // A playing clip that moves the legs owned them on the last solve: leg IK
    // (Pin feet, the leg handles) and the pelvis lock that comes with it were
    // bypassed, so the drawer and viewport keep those controls inactive.
    bool clip_driving_legs = false;
    // What the clip worker binds this character's clips to (bind and idle
    // skeletons); null when clips cannot play on it. The Browse clips stick
    // figure samples through it (sample_clip_pose).
    std::shared_ptr<const clip_service::Shape> clip_shape;
    // Secondary motion (dolly_rig_cloth.hpp): detected pieces per kind (coat,
    // hair, chain, anatomical tail), simulated nodes (0: nothing to drape) and whether the
    // last solve applied the pass.
    std::uint32_t cloth_pieces[4]{};
    std::uint32_t cloth_nodes = 0;
    bool cloth_live = false;
    // Hands, face and extras this skeleton offers (rig::kFeature* bits,
    // dolly_rig_expressions.hpp): the Pose page shows only these sections.
    std::uint32_t detail_features = 0;
    // Look at camera found the viewport camera on the last solve.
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
    std::vector<rig::BoneOverride> ik_bake[rig::kLimbCount];
    // The character's root (model -> world) on the last solve: IK targets
    // live in model space, the viewport handles in world space.
    float root_position[3]{};
    rig::Quat root_rotation{};
    float root_scale = 1.0f;
    // The placed object's own transform on the last solve, before the
    // animator's Root: consumers that re-seat a solved bone on the object's
    // shown transform (Cinema Look-At / Rack Focus, Stage FX anchors) rebase
    // against it so the Root's offset and turn are kept, not cancelled.
    float object_position[3]{};
    rig::Quat object_rotation{0.0f, 0.0f, 0.0f, 1.0f};
    // Bodygroups (dolly_rig_appearance.hpp). `mesh_loaded`: the worker read
    // the model's mesh groups (`mesh_groups`, `mesh_default`); `mesh_mask` is
    // what the object shows; `mesh_supported` false when this build's mask
    // layout was not verified (the drawer greys the toggles).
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
    // World frame of each muzzle socket (rig::Muzzle: main, left, right) on
    // the last solve, bit per socket that resolved; `muzzle_authored` marks
    // the sockets the model authors (a clear bit with a set valid bit rides a
    // weapon bone found by name). Stage FX muzzle anchors ride these.
    rig::BoneTransform muzzle_frames[3]{};
    std::uint32_t muzzle_valid = 0;
    std::uint32_t muzzle_authored = 0;
    // World frame of every bone on the last solve (one per `names` entry):
    // what a prop attached to any bone rides on, and the frame the viewport
    // gizmo converts that prop's drags through (rig::resolve_attach_frame).
    std::vector<rig::BoneTransform> bone_frames;
    // Posed world body orientation of every bone (one per `names` entry):
    // rotating +X/+Y/+Z by body_frames[b] gives the bone's posed forward, left
    // and up directions in world space (follows clips, idle, IK, constraints, cloth).
    std::vector<rig::Quat> body_frames;
    // Where the clip's root motion (and the travel of chained strips before
    // it) carried the mesh away from the object's own position, in world
    // units on the last solve. Set only past 0.5 u: the viewport marker and
    // gizmo draw there so they follow the walking character.
    float root_motion_world[3]{0, 0, 0};
    bool has_root_motion_offset = false;
};

// Bridge worker: the editor's last accepted block (already decoded). An empty
// config removes every spawned object on the next game-thread tick.
void submit_desired(const SceneSandboxConfig& config) noexcept;
// Bridge worker: the editor's last accepted DLYRIG01 pose block. Rigged rows
// with no entry rest in their bind pose.
void submit_pose(const rig::PoseConfig& config) noexcept;

// Overlay thread: the live rig of `uid`, or null when the row is not a live
// rigged character (static fallback, pending load, deleted, other world).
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

// Game/render thread: reconcile and create/update/delete engine objects.
void tick_on_game_thread() noexcept;

// Overlay thread: the live pose of the object the user is dragging with the 3D
// gizmo. tick_on_game_thread() merges it into its private copy of the desired
// list right before reconciling, so props and lights (and their shadows) follow
// the cursor at frame rate. `clear_drag_override` returns to the published
// pose; both calls are thread-safe and do nothing when the uid is not present.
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
// Overlay thread: the live pelvis height (model units, clamped to
// rig::kPelvisMax) of a viewport modal pelvis move. It shares the IK drag
// override (one live IK gesture at a time); clear_ik_drag_override() ends it.
void set_ik_pelvis_drag_override(std::uint32_t uid, float pelvis_z) noexcept;
void clear_ik_drag_override() noexcept;
// Overlay thread: a hash of every active live drag override above (prop and
// light gizmo, bone ring, IK limb and pelvis). It changes on every frame a
// dragged value moves, so a preview of the scene can recapture mid-drag.
std::uint64_t live_drag_fingerprint() noexcept;

// Overlay thread: the Scene drawer tile drag's live 3D preview. One model
// (`model_path`, a stock "models/.../x.vmdl_c" path) follows the drop point
// while the tile is held over the world: a character as an animatable object
// standing in its bundled idle pose, anything else as a static prop. It lives
// in its own slot, apart from the placed rows: it never counts as a spawned,
// rigged or attached row, never reaches the reconciler, Undo or the sound
// block. `hold_drag_preview_for_handoff` (the drop) keeps it in place until
// the placed row spawns at that point or 0.5 s pass, so the release never
// flickers; `clear_drag_preview` (Escape, a cancel, leaving the world, a
// release over the drawer) removes it on the next game tick. Thread-safe.
void set_drag_preview(const char* model_path, bool is_character, const float position[3],
                      const float angles[3], float scale) noexcept;
void hold_drag_preview_for_handoff() noexcept;
void clear_drag_preview() noexcept;

// ----- Animation clips (Rig drawer Clips page) -----------------------------------
// Clip categories in vnmclip::Category order.
inline constexpr unsigned kClipCategoryCount = 7;
inline constexpr const char* kClipCategoryLabels[kClipCategoryCount] = {
    "Idle", "Move", "Combat", "Ability", "Melee", "Hideout / UI", "Other"};

// One clip of a character's catalog.
struct ClipRow {
    std::uint32_t id = 0;       // vnmclip::clip_id of `path` (the DLYRIG01 clip id)
    std::uint8_t category = 6;  // kClipCategoryLabels index
    bool additive = false;      // shown as ADD (plays its +non_additive variant)
    bool additive_only = false; // additive with no +non_additive variant (ADDITIVE badge)
    bool looping = false;       // shown as LOOP
    bool own = true;            // the character's own clip; else shared / another hero
    std::uint32_t frames = 0;
    float duration = 0.0f;
    std::string name;      // "Ability Charge Start"
    std::string owner;     // "" for own clips, else "Haze", "Shared", ...
    std::string path;      // lowercase stock ".vnmclip_c" path
    std::string haystack;  // lowercase "<name> <owner> <stem>" for the search
};
// A character's clips: its own (`own_count` rows first) and, when `shared`,
// every shared and other hero's clip whose skeleton retargets by bone name.
struct ClipCatalog {
    std::string model;  // lowercase "models/.../x.vmdl"
    bool shared = false;
    bool ready = false;
    bool failed = false;
    std::string error;
    std::uint32_t own_count = 0;
    double build_ms = 0.0;
    std::vector<ClipRow> rows;
};
// Overlay thread: the catalog of `model`. Never blocks: a new request starts on
// the clip worker and this returns a not-ready catalog until the index lands.
// `vpk_hint` is the stock pak01_dir.vpk the model catalog named (used only when
// the running game's own path does not resolve).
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

// What one character's clip showed on the last game tick.
struct ClipStatus {
    std::uint32_t uid = 0;
    std::uint32_t clip_id = 0;  // the clip shown (preview or committed), 0 none
    bool preview = false;
    bool loading = false;      // decoding on the clip worker
    bool failed = false;       // unknown id or an undecodable clip
    bool retargeted = false;   // another skeleton's clip, matched by bone name
    float time = 0.0f;         // clip-local seconds of the shown frame
    float duration = 0.0f;
    std::uint32_t frames = 0;
    std::uint32_t matched = 0;  // target bones the clip drives
    bool has_root_motion = false;  // the shown clip bakes travel (DecodedClip)
};
// Overlay thread: false when `uid` showed no clip.
bool clip_status(std::uint32_t uid, ClipStatus& out) noexcept;
// Any thread: -1 while clip `clip_id` has never been decoded, else 1 when it
// loops seamlessly (its last frame repeats the first), 0 when not. Reads
// cached decode metadata only; never decodes.
int clip_seamless_state(std::uint32_t clip_id) noexcept;
struct ClipMotionInfo {
    int state = -1;  // -1 unknown, 0 none, 1 native, 2 foot-plant, 3 velocity fallback
    float speed = 0.0f;
    bool default_tie = false;
};
// Any thread: decoded root-motion summary for `clip_id` (cached metadata only).
ClipMotionInfo clip_motion_info(std::uint32_t clip_id) noexcept;
// Any thread: -1 while clip `clip_id` has never been decoded, else 1 when it
// carries root motion (native or synthesized), 0 when it stays in place.
int clip_root_motion_state(std::uint32_t clip_id) noexcept;

// One frame of a clip on a character's skeleton in model space, for the
// Browse clips stick figure.
enum class ClipPoseState : std::uint8_t { Loading = 0, Ready, Failed };
struct ClipPose {
    std::vector<float> positions;  // x, y, z per skeleton bone (model space)
    float time = 0.0f;             // clip-local seconds of the frame
    float duration = 0.0f;
    std::uint32_t frames = 0;
    std::uint32_t matched = 0;  // target bones the clip drives
    std::uint32_t bones = 0;    // target skeleton bones
    bool retargeted = false;    // another skeleton's clip, matched by bone name
};
// Overlay thread: clip `id` sampled at `time` seconds on `uid`'s skeleton (its
// Idle base when the character rests in Idle) through the clip worker's
// decoded clip. Never blocks and never reads the disk: Loading queues the
// decode once and returns at once; Failed for a row that is not a live rigged
// character, an unknown id or a clip that cannot bind. `out.positions` is
// reused, so a steady preview allocates nothing.
ClipPoseState sample_clip_pose(std::uint32_t uid, std::uint32_t id, double time, bool loop,
                               bool in_place, ClipPose& out) noexcept;

// Freeze to pose. The overlay asks; the next game tick solves the frame it
// shows (clip, quick controls and bone overrides) into at most 64 bone
// overrides on the character's base preset (rig::freeze_overrides).
// Overlay thread: snap a character's coat, hair and chain drape back to rest
// on the next tick (the drawer's Cloth Reset). Settings are untouched.
void reset_cloth(std::uint32_t uid) noexcept;

void request_clip_freeze(std::uint32_t uid) noexcept;
// Overlay thread: the solved overrides, once; false while pending.
bool take_clip_freeze(std::uint32_t uid, std::vector<rig::BoneOverride>& out) noexcept;

// View thread: the replay clock the clips follow while the replay plays, so a
// recorded clip stays in step with the footage. When it is paused the stage
// keeps time with the wall clock.
void set_session_clock(double replay_time, bool moving) noexcept;
// View thread: the Stage timescale (0.05..4; 1 on a replay). While no replay
// or shot moves the clock, the wall-clock steps of single clips, Anim Play
// and cloth are scaled by it; a playing shot already runs at its own speed.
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
// View thread: characters a live Stage FX cue rides on a body anchor (up to
// kFxTargetCount uids, 0 = unused). They bypass the same throttle so an effect
// on a hand or the head follows every frame of a clip.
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
// View thread: shot seconds while a camera path plays or records (negative
// otherwise). A capture then shows the timeline frame-accurately from the
// shot start; a value not refreshed for a few ticks is ignored.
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
// Escape, a session change or a teardown: stop the dock's Play and drop a
// scrub with no editor action. Never touches ImGui.
void clear_anim_overrides() noexcept;
// What the timeline showed on the last game tick, for the dock's playhead.
struct AnimClock {
    bool active = false;     // a timeline with at least one track
    // The clock runs (scrub, Play, Loop) whenever a timeline block is
    // published, even an empty one or one with camera keys only.
    bool running = false;
    double time = 0.0;       // timeline seconds
    bool playing = false;    // the dock's Play
    bool scrubbing = false;  // a live scrub (or collab mirror) holds the time
    bool fx_active = false;  // Stage FX cues may run (playing, live scrub, shot, replay)
    bool shot = false;       // a camera path drives it (shot seconds)
    bool replay = false;     // a moving replay drives it
    bool loop = true;
    float duration = anim::kDurationDefault;
    std::uint32_t sequence = 0;
};
AnimClock anim_clock() noexcept;

// Onion-skin ghosts (the Anim dock's Ghosts pill): the character either side
// of the timeline clock (blocking::ghost_targets), each side its bracketing
// Pose key, else its bracketing Move key, else (blocking a clip) the playhead
// -/+ 0.25 s. Solved on the game thread as the character shows at that time:
// its clip strips, its pose (the key's, else the pose track's) and the Move
// track's root. `links` are the stick figure's bone pairs
// (blocking::ghost_links); `origins` x, y, z per skeleton bone.
struct OnionGhost {
    bool valid = false;
    std::uint8_t source = 0;  // blocking::GhostSource: 1 Pose, 2 Move, 3 Clip
    std::uint32_t key = 0;    // the pose / move key's timeline index (0 for Clip)
    float time = 0.0f;
    std::vector<float> origins;
};
struct OnionSkinSnapshot {
    std::uint32_t uid = 0;
    std::vector<std::uint16_t> links;
    OnionGhost previous, next;
};
// Overlay thread: the character whose ghosts to solve (0 stops). Cheap; the
// game thread re-solves only when the bracketing keys, the timeline or the
// character change.
void set_onion_skin_target(std::uint32_t uid) noexcept;
// Overlay thread: the last published ghosts, or null.
std::shared_ptr<const OnionSkinSnapshot> onion_skin() noexcept;

// Bridge worker / session release: delete every owned object through the scene
// system, release cached model references, join the loader and remove the hook.
void shutdown() noexcept;

SceneSandboxRuntimeStatus status() noexcept;
// Copies the last error text into `dst` (always terminated) under the
// writer's lock; returns its length.
std::size_t copy_last_error(char* dst, std::size_t cap) noexcept;

} // namespace dolly::scene_sandbox_runtime

namespace dolly {
using SceneSandboxRuntimeStatus = scene_sandbox_runtime::SceneSandboxRuntimeStatus;
} // namespace dolly
