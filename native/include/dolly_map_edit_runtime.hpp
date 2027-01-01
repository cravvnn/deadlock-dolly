#pragma once
// Interactive Map Pieces & Click-to-Mute Map Lamps runtime (DLYMAP01).
//
// Observes non-Dolly, non-hero CSceneObject* entries and map light entities in
// fixed-capacity, zero-allocation tables, supports ray/depth picking of map
// pieces and screen-space picking of map lamps, and applies/restores
// hide/mute/transform overrides with strict backup-before-mutate and
// world-generation staleness guards.
//
// All CSceneObject field offsets match Deadlock build 6965 verbatim
// (see dolly_scene_sandbox_runtime_win.cpp).

#include "dolly_map_edit_wire.hpp"

#include <cstddef>
#include <cstdint>

namespace dolly::map_edit_runtime {

// Reviewed build-6965 CSceneObject / CLightObjectDesc / CBarnLightObjectDesc offsets.
inline constexpr std::size_t kObjectBoundsBlock = 0x20;
inline constexpr std::size_t kBoundsBlockMins = 0x00;
inline constexpr std::size_t kBoundsBlockMaxs = 0x10;
inline constexpr std::size_t kObjectPropMatrix = 0x30;
inline constexpr std::size_t kObjectRenderableHandle = 0x78;
inline constexpr std::size_t kObjectFlags = 0x90;
inline constexpr std::size_t kObjectTypeFlags = 0x98;
inline constexpr std::uint64_t kObjectTypeOverlay = 0x2000ULL;
inline constexpr std::uint64_t kObjectTypeDisabledBit = 1ULL << 60;
inline constexpr std::size_t kObjectRenderByte = 0xB2;
inline constexpr std::uint8_t kObjectRenderHiddenBit = 0x10;
inline constexpr std::size_t kObjectWorld = 0xD0;
inline constexpr std::size_t kObjectOwner = 0xD8;
inline constexpr std::size_t kObjectBoneCount = 0xF0;
inline constexpr std::size_t kObjectBones = 0xF8;
inline constexpr std::size_t kObjectLightDesc = 0x100;
inline constexpr std::size_t kLightDescColor = 0x04;
inline constexpr std::size_t kLightDescCastShadows = 0x3D;
inline constexpr std::size_t kLightDescContrib0 = 0x78;
inline constexpr std::size_t kObjectLightCastShadows = 0x221;
inline constexpr std::size_t kObjectBarnDesc = 0x110;
inline constexpr std::size_t kBarnDescColor = 0xB4;
inline constexpr std::size_t kBarnDescFlags = 0xED;
inline constexpr std::uint8_t kBarnFlagLit = 0x02;
inline constexpr std::size_t kObjectBarnWriting = 0x270;
inline constexpr std::uint64_t kObjectFlagVisible = 0x2ULL;
inline constexpr std::uint32_t kNoOwner = 0xFFFFFFFFu;

// Reviewed build-6965 CSceneWorld static/dynamic object list offsets (slot 7 @ 0x14D9C0).
inline constexpr std::size_t kWorldStaticList = 0xA0;
inline constexpr std::size_t kWorldDynamicList = 0xC0;
inline constexpr std::size_t kWorldListCountOff = 0x0C;
inline constexpr std::size_t kWorldListPtrOff = 0x18;
inline constexpr std::size_t kWorldListEntryStride = 0x30;
inline constexpr std::size_t kWorldListMinsOff = 0x00;
inline constexpr std::size_t kWorldListMaxsOff = 0x10;
inline constexpr std::size_t kWorldListObjOff = 0x28;

// Verified build-6965 scenesystem.dll vtable RVAs (RTTI-checked).
inline constexpr std::uintptr_t kVtableAggregateObject = 0x611060;
inline constexpr std::uintptr_t kVtableSceneObject = 0x611198;
inline constexpr std::uintptr_t kVtableAnimatableObject = 0x6128F8;
inline constexpr std::uintptr_t kVtableClutterObject = 0x612FB8;
inline constexpr std::uintptr_t kVtableInstancedMeshObject = 0x613CE0;
inline constexpr std::uintptr_t kVtableMeshBuilderObject = 0x613E70;
inline constexpr std::uintptr_t kVtableBarnLightObject = 0x61AF18;
inline constexpr std::uintptr_t kVtableLightProbeVolumeObject = 0x61AF60;
inline constexpr std::uintptr_t kVtableFarfieldProbeVolumeObject = 0x61AF80;
inline constexpr std::uintptr_t kVtableLightObject = 0x61B028;

// Verified build-6965 scenesystem.dll CConVar<bool> ConVarData* slot RVAs
// (ConVarRef global + 0x08 -> ConVarData*, name at +0x00, bool value at +0x58).
// Toggling these disables baked lightmaps, map sunlight, and stationary map lights
// while leaving lb_enable_envmaps, CEnvMapSceneObject, CSceneLightProbeVolumeObject,
// and Dolly-owned dynamic Stage lights completely untouched.
inline constexpr std::uintptr_t kCvarDisableBakedLightingPtrRva = 0x956100;
inline constexpr std::uintptr_t kCvarEnableStationaryLightsPtrRva = 0x956D58;
inline constexpr std::uintptr_t kCvarEnableSunlightPtrRva = 0x956F68;
inline constexpr std::size_t kConVarNameOff = 0x00;
inline constexpr std::size_t kConVarValueByteOff = 0x58;

inline constexpr std::size_t kMaxObservedObjects = 16384;
inline constexpr std::size_t kMaxObservedLamps = 1024;
inline constexpr std::size_t kMaxObservedProbes = 512;
inline constexpr std::size_t kMaxObservedEmissives = 512;
inline constexpr std::size_t kMaxLampFrusta = 6;
inline constexpr std::size_t kMaxExcludedObjects = 512;
inline constexpr std::size_t kMaxExcludedOwners = 32;

inline constexpr float kMaxPickableHullDiag = 6000.0f;
inline constexpr float kMaxPickableArchDiag = 24000.0f;
inline constexpr float kMaxVisibleOverlayArchDiag = 1600.0f;
inline constexpr float kDepthHitPadHU = 18.0f;
inline constexpr float kDepthOccludeSlackHU = 40.0f;
inline constexpr float kMaxRayPickDistHU = 3072.0f;
inline constexpr float kRematchPosToleranceHU = 4.0f;
inline constexpr float kRematchSizeToleranceHU = 4.0f;
inline constexpr float kLampFrustumGroupTolHU = 6.0f;

enum PieceClass : std::uint8_t {
    kPieceUnknown = 0,
    kPieceStaticProp = 1,
    kPieceDynamicProp = 2,
    kPieceInstancedProp = 3,
    kPieceClutter = 4,
    kPieceArchitecture = 5,
};

using SyncFlagsFn = void(__fastcall*)(void* scene, void* obj);
using SetBoundsFn = void(__fastcall*)(void* scene, void* obj, const float* mins,
                                      const float* maxs);
using BoundsRefreshFn = void(__fastcall*)(void* obj);

struct PickedCandidate {
    std::uint64_t piece_key = 0;
    std::uint8_t kind = map_edit_wire::kKindPiece;
    std::uint8_t piece_class = kPieceUnknown;
    std::uint8_t part_count = 1;
    bool movable = true;
    bool is_light = false;
    void* scene_object = nullptr;
    std::uintptr_t entity_ptr = 0;
    float orig_pos[3]{};
    float orig_size[3]{};
    float mins[3]{};
    float maxs[3]{};
    float radius = 0.0f;
    float hit_distance = 0.0f;
};

struct VisiblePiece {
    std::uint64_t piece_key = 0;
    std::uint8_t piece_class = kPieceUnknown;
    bool movable = true;
    bool hidden = false;
    void* scene_object = nullptr;
    float orig_pos[3]{};
    float orig_size[3]{};
    float mins[3]{};
    float maxs[3]{};
    float screen_x = 0.0f;
    float screen_y = 0.0f;
    float distance = 0.0f;
};

struct VisibleLamp {
    std::uint64_t piece_key = 0;
    std::uintptr_t entity_ptr = 0;
    void* scene_light_obj = nullptr;
    float pos[3]{};
    float radius = 256.0f;
    float screen_x = 0.0f;
    float screen_y = 0.0f;
    float distance = 0.0f;
    bool muted = false;
};

struct RuntimeStatus {
    std::uint32_t observed_pieces = 0;
    std::uint32_t observed_lamps = 0;
    std::uint32_t active_backups = 0;
    std::uint32_t hidden_count = 0;
    std::uint32_t world_generation = 0;
    std::uint64_t world_ptr = 0;
    std::uint64_t stale_skips = 0;
    bool baked_lighting_disabled = false;
};

// Configures the live scenesystem.dll base address so vtable classification
// distinguishes real geometry/lights from invisible proxy/volume objects.
// When scene_base points to a real PE64 image, the 10 primary vtable RVAs are
// resolved dynamically via MSVC x64 RTTI; synthetic bases keep the kVtable* defaults.
void set_scene_module_base(std::uintptr_t scene_base) noexcept;

// Optional dynamic ConVarData* resolver (e.g. via tier0 ICvar) returning the
// ConVarData* address for a ConVar name (name at +0x00, bool value at +0x58).
using FindCvarDataFn = std::uintptr_t (*)(const char* name) noexcept;
void set_cvar_resolver(FindCvarDataFn fn) noexcept;

// Walks CSceneWorld static (+0xA0) and dynamic (+0xC0) object tables under SEH
// to register real renderable map pieces and live dynamic/stationary map lights.
void scan_scene_world(void* world, std::uint32_t frame) noexcept;

// Producer/render hot path: zero heap allocations, try-lock non-blocking.
// Observes non-Dolly, non-hero CSceneObject* entries for picking and rematching.
void observe_scene_object(void* obj, std::uint32_t owner, std::uint32_t frame) noexcept;

// Entity walk helper: registers live C_BarnLight / map light entities.
void observe_lamp_entity(std::uintptr_t ent, const float pos[3], float radius,
                         void* scene_light_obj, void* world_ptr = nullptr,
                         std::uint32_t frame = 0) noexcept;

// Wait-free O(1) render/producer hot-path hidden check (1 atomic load when idle).
bool is_object_hidden(void* obj) noexcept;

// Reports whether a tracked piece key can be moved/rotated/scaled (true for
// CSceneObject / CSceneAnimatableObject / instanced / clutter / mesh-builder
// props) or is hide-only baked world geometry (false for CAggregateSceneObject).
bool is_piece_movable(std::uint64_t piece_key) noexcept;

// Exclusion lists maintained by sandbox / follow runtimes so Dolly-owned props
// and live hero entities are never picked or mutated as map pieces.
void set_dolly_owned_objects(void* const* objects, std::size_t count) noexcept;
void set_hero_owner_handles(const std::uint32_t* handles, std::size_t count) noexcept;

// Ray + optional depth hit pick over observed live map pieces.
// Prefers the tightest AABB containing depth_hit_world (within 6 HU pad) when
// depth_hit_valid is true, otherwise closest front-most ray-AABB hit. Excludes
// giant world hulls (diag > 3600 HU) and Dolly-owned sandbox objects.
bool pick_piece_ray(const float ray_origin[3], const float ray_dir[3], bool depth_hit_valid,
                    const float depth_hit_world[3], PickedCandidate& out_candidate) noexcept;

// Projects nearby on-screen selectable map objects (individual bounds) for the
// Edit Map Pieces viewport overlay (sorted nearest-first).
std::size_t snapshot_visible_pieces(const float cam_pos[3], const float cam_angles[3],
                                    float horizontal_fov_deg, float viewport_w, float viewport_h,
                                    float max_dist, VisiblePiece* out_pieces,
                                    std::size_t capacity) noexcept;

// Projects observed live map lamps within max_dist onto screen coordinates for
// Kara viewport markers (sorted nearest-first).
std::size_t snapshot_visible_lamps(const float cam_pos[3], const float cam_angles[3],
                                   float horizontal_fov_deg, float viewport_w, float viewport_h,
                                   float max_dist, VisibleLamp* out_lamps,
                                   std::size_t capacity) noexcept;

// Screen-space click pick over projected live map lamps within pick_radius_px.
bool pick_lamp_screen(float cursor_x, float cursor_y, float pick_radius_px,
                      const float cam_pos[3], const float cam_angles[3],
                      float horizontal_fov_deg, float viewport_w, float viewport_h,
                      VisibleLamp& out_lamp) noexcept;

// Reconciles desired DLYMAP01 overrides against observed live objects in `world`.
// Takes a complete original backup before any mutation, skips stale-world
// objects across world transitions, and restores every original byte and matrix
// when rows are removed or cleared.
void sync_desired(const map_edit_wire::Config& desired, void* world, void* scene,
                  SyncFlagsFn sync_flags, SetBoundsFn set_bounds,
                  BoundsRefreshFn bounds_refresh) noexcept;

// World-generation-aware overload for callers tracking explicit generations
// (e.g. dolly_scene_sandbox_runtime_win.cpp::gWorldGeneration).
void sync_desired_with_generation(const map_edit_wire::Config* desired, void* world,
                                  std::uint32_t world_generation, void* scene,
                                  SyncFlagsFn sync_flags, SetBoundsFn set_bounds,
                                  BoundsRefreshFn bounds_refresh,
                                  BoundsRefreshFn light_bounds_refresh = nullptr) noexcept;

// Called from CSceneWorld::Destroy hook: drops all backups and caches for
// `dying_world` WITHOUT dereferencing any old-world CSceneObject*.
void on_world_destroyed(void* dying_world) noexcept;

// Called on editor disconnect / shutdown: restores all backups cleanly if
// `world_still_alive`, otherwise drops them without writing stale pointers.
void reset_on_disconnect(bool world_still_alive, void* scene, SyncFlagsFn sync_flags,
                         SetBoundsFn set_bounds, BoundsRefreshFn bounds_refresh,
                         BoundsRefreshFn light_bounds_refresh = nullptr) noexcept;

RuntimeStatus status() noexcept;

// Overrides scenesystem.dll lighting ConVarData* slots for isolated unit tests.
void set_light_cvar_slots_for_test(void** baked_slot, void** stationary_slot,
                                   void** sunlight_slot) noexcept;

// Clears all static state (for isolated unit tests).
void reset_for_test() noexcept;

// Reports whether a CModel / renderable asset path is a non-editable FX card,
// smoke/steam plume, volumetric cloud, particle model, or overlay sheet.
bool is_excluded_fx_model_name(const char* name) noexcept;

// Reports whether a CModel / renderable asset path is a pure emissive lit
// window, neon sign, lightbox, or lamp-bulb glow mesh that should dim/hide
// under "All lights off" without touching cars, lamp posts, or metal surfaces.
bool is_emissive_window_model_name(const char* name) noexcept;

// Pure math helper exposed for testing: composes orig_matrix with delta
// position/angles/scale around pivot_pos and transforms orig_mins/orig_maxs.
void compose_piece_transform(const float orig_matrix[3][4], const float pivot_pos[3],
                             const float target_pos[3], const float delta_angles[3], float scale,
                             const float orig_mins[3], const float orig_maxs[3],
                             float out_matrix[3][4], float out_mins[3],
                             float out_maxs[3]) noexcept;

} // namespace dolly::map_edit_runtime
