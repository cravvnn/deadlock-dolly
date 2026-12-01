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
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "dolly_rig_pose.hpp"
#include "dolly_scene_sandbox.hpp"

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
    // Which quick controls this skeleton can drive (bit per rig::Control).
    std::uint32_t control_mask = 0;
    // The model has a bundled idle preset that fits this skeleton, and the
    // base the last solve used.
    bool idle_available = false;
    rig::Preset preset = rig::Preset::Bind;
};

// Bridge worker: the editor's last accepted block (already decoded). An empty
// config removes every spawned object on the next game-thread tick.
void submit_desired(const SceneSandboxConfig& config) noexcept;
void clear_desired() noexcept;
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

// Bridge worker / session release: delete every owned object through the scene
// system, release cached model references, join the loader and remove the hook.
void shutdown() noexcept;

SceneSandboxRuntimeStatus status() noexcept;
const char* last_error() noexcept;

} // namespace dolly::scene_sandbox_runtime

namespace dolly {
using SceneSandboxRuntimeStatus = scene_sandbox_runtime::SceneSandboxRuntimeStatus;
} // namespace dolly
