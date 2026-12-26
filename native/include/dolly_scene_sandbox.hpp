#pragma once
// Scene sandbox core: the DLYSCN01 wire block, the editor's placed items, the
// Source-space transform and light parameter math, and the pure reconciler.
//
// Nothing here touches Windows, the engine or shared memory. The native runtime
// (dolly_scene_sandbox_runtime_win.cpp) and the editor wire binding
// (dolly_editor_win.cpp) are the only code that does, and both are built on
// these functions so the engine-facing behaviour stays unit-testable:
//
//   * wire decode + per-row validation (docs/internal/SCENE_SANDBOX_WIRE.md),
//   * models/.../*.vmdl_c -> models/.../*.vmdl source path normalization,
//   * Source (pitch, yaw, roll) + position + scale -> CTransform, matrix3x4
//     and forward direction,
//   * CLightObjectDesc (0x120) construction and the pure cone/color fallback
//     for the client normalizer,
//   * the desired-list -> live-handle reconciler.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "dolly_fog_volume.hpp"
#include "dolly_wind_fluid_dx11.hpp"

namespace dolly::scene_sandbox {

inline constexpr char kMagic[8] = {'D', 'L', 'Y', 'S', 'C', 'N', '0', '1'};
// ABI 2 appends a light `softness` (0..1) to every row (396-byte rows).
inline constexpr std::uint32_t kAbi = 2;
inline constexpr std::size_t kMaxItems = 64;
inline constexpr std::size_t kModelBytes = 256;
inline constexpr std::size_t kNameBytes = 64;
inline constexpr std::size_t kCacheDirBytes = 260;
inline constexpr std::uint32_t kAllSelected = 0xFFFFFFFFu;

inline constexpr std::uint32_t kHeaderActive = 1;
inline constexpr std::uint32_t kHeaderThumbs = 2;
inline constexpr std::uint32_t kHeaderFlagMask = 3;

inline constexpr std::uint32_t kRowVisible = 1;
inline constexpr std::uint32_t kRowShadows = 2;
inline constexpr std::uint32_t kRowPlayers = 4;
inline constexpr std::uint32_t kRowLight = 8;
inline constexpr std::uint32_t kRowRig = 16;
inline constexpr std::uint32_t kRowPlume = 128;
inline constexpr std::uint32_t kRowVolumetricFog = 256;
inline constexpr std::uint32_t kRowAttachCamera = 512;
inline constexpr std::uint32_t kRowNaturalFalloff = 1024;
inline constexpr std::uint32_t kRowFogVolume = 2048;
inline constexpr std::uint32_t kRowCustomMesh = 1u << 26;
inline constexpr std::uint32_t kRowHeroIsolationLight = 1u << 27;
inline constexpr std::uint32_t kRowFogHeightShift = 16;
inline constexpr std::uint32_t kRowFogHeightMask = 0x00FF0000u;
inline constexpr std::uint32_t kRowFlagMask =
    31 | kRowPlume | kRowVolumetricFog | kRowAttachCamera | kRowNaturalFalloff | kRowFogVolume |
    kRowCustomMesh | kRowHeroIsolationLight;
inline constexpr std::uint32_t kRowRetiredLightMode = 96;
static_assert((kRowFlagMask & kRowRetiredLightMode) == 0, "retired bits are never reused");
static_assert((kRowFlagMask & kRowFogHeightMask) == 0, "fog height bits never overlap row flags");

inline constexpr std::uint32_t kLibraryCount = 19;
inline constexpr std::uint32_t kFirstLightIndex = 7;
inline constexpr std::uint32_t kLastLightIndex = 13;
inline constexpr std::uint32_t kStockPropIndex = 14;
inline constexpr std::uint32_t kPlumeIndex = 15;
inline constexpr std::uint32_t kFogVolumeIndex = 16;
inline constexpr std::uint32_t kCustomMeshIndex = 17;
inline constexpr std::uint32_t kText3dIndex = 18;
// SceneSandboxPlaceLight `value`: 0..4 the wire light types, kPlacePlume a
// volumetric plume (dolly/editor_dispatch.py SCENE_SANDBOX_PLACE_PLUME),
// kPlaceFogVolume a localized SDF fog volume (SCENE_SANDBOX_PLACE_FOG_VOLUME).
inline constexpr std::uint32_t kPlacePlume = 5;
inline constexpr std::uint32_t kPlaceFogVolume = 6;
inline constexpr std::uint32_t kWireOmni = 0;
inline constexpr std::uint32_t kWireSpot = 1;
inline constexpr std::uint32_t kWireDirectional = 2;
inline constexpr std::uint32_t kWireOrtho = 3;
inline constexpr std::uint32_t kWireBarn = 4;
inline constexpr std::uint32_t kWireLightTypeCount = 5;

// Engine CLightObjectDesc light types (SHADOW_RE_NOTES.md §3). The wire order is
// 0 omni, 1 spot, 2 directional, 3 ortho, 4 barn; the engine order is
// 1 omni, 2 directional, 3 spot, 4 ortho. They are NOT the same.
// CreateLightObject (scene 0xD31A0) case 5 is not a barn light: it builds a
// +/-range box light with no direct illumination (the client only uses it for
// the WorldRenderer/EnvironmentMaps path at client 0xA96BD0). Real barn lights
// are CSceneBarnLightObject, created through CBarnLightObjectDesc, not through
// CreateLightObject (see build_barn_light below). Only when the barn-light
// entry points are unavailable does the wire barn fall back to an engine ortho
// light: a rectangular parallel beam whose aperture is +0x84/+0x88.
inline constexpr std::uint32_t kEngineOmni = 1;
inline constexpr std::uint32_t kEngineDirectional = 2;
inline constexpr std::uint32_t kEngineSpot = 3;
inline constexpr std::uint32_t kEngineOrtho = 4;
inline constexpr std::uint32_t kEngineEnvironmentBox = 5;

inline constexpr float kPositionLimit = 1.0e6f;
inline constexpr float kAngleLimit = 1.0e5f;
inline constexpr float kScaleMin = 0.05f;
inline constexpr float kScaleMax = 20.0f;
inline constexpr float kIntensityMin = 0.0f;
inline constexpr float kIntensityMax = 100.0f;
inline constexpr float kRadiusMin = 16.0f;
inline constexpr float kRadiusMax = 16384.0f;
inline constexpr float kDirectionalReach = kRadiusMax;
inline constexpr float kInnerConeMin = 0.0f;
inline constexpr float kInnerConeMax = 89.0f;
inline constexpr float kOuterConeMin = 1.0f;
inline constexpr float kOuterConeMax = 89.5f;
inline constexpr float kSoftnessMin = 0.0f;
inline constexpr float kSoftnessMax = 1.0f;
// Barn-backed light extension (DLYLGT01): an independent vertical barn-door
// softness (kSoftYLinked = follow `softness`) and the luminaire scale.
inline constexpr float kSoftYLinked = -1.0f;
inline constexpr float kLuminaireScaleMin = 0.1f;
inline constexpr float kLuminaireScaleMax = 10.0f;
inline constexpr float kPlumeDensityMax = 4.0f;
inline constexpr float kPlumeRadiusMin = 32.0f;
inline constexpr float kPlumeRadiusMax = 2048.0f;
inline constexpr float kPlumeConeMin = 5.0f;
inline constexpr float kPlumeConeMax = 89.5f;
inline constexpr float kPlumeJetMax = 2000.0f;
inline constexpr std::uint32_t kMaxPlumes = env::kMaxFluidEmitters;
inline constexpr std::uint32_t kMaxFogVolumes = fog::kMaxFogVolumes;
inline constexpr std::uint32_t kPlumePresetCount = 4;
inline constexpr const char* kPlumePresetLabels[kPlumePresetCount] = {"Smoke", "Steam", "Mist",
                                                                      "Ember"};
inline constexpr std::uint32_t kFogPresetCount = 4;
inline constexpr const char* kFogPresetLabels[kFogPresetCount] = {"Alley", "Mist", "Crypt",
                                                                  "Neon"};
inline constexpr double kKelvinMin = 2000.0;
inline constexpr double kKelvinMax = 10000.0;
inline constexpr double kKelvinDefault = 5600.0;
void kelvin_to_rgb(double kelvin, double rgb[3]) noexcept;
double rgb_to_kelvin(const double rgb[3]) noexcept;
float srgb_to_linear(float channel) noexcept;

inline constexpr std::size_t kHeaderBytes = 296;
inline constexpr std::size_t kRowBytes = 396;
inline constexpr std::size_t kBlockBytes = kHeaderBytes + kMaxItems * kRowBytes;

// CLightObjectDesc (scenesystem, build 6883): 0x120 bytes, copied into the
// light object at +0x100. CLightObjectDesc::Normalize lives in client.dll.
inline constexpr std::size_t kLightDescBytes = 0x120;

// CTransform (meshsystem build 6883): pos[3], scale, quat[4] = 32 bytes.
inline constexpr std::size_t kEngineTransformBytes = 32;

#pragma pack(push, 1)
// `<8s7I260s>` from the wire contract.
struct SceneSandboxWireHeader {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t count;
    std::uint32_t selected;
    std::uint32_t capacity;
    std::uint32_t reserved;
    char cache_dir[kCacheDirBytes];
};
// `<4I14f256s64sf>` from the wire contract (ABI 2 appends softness).
struct SceneSandboxWireRow {
    std::uint32_t uid;
    std::uint32_t flags;
    std::uint32_t library_index;
    std::uint32_t light_type;
    float position[3];
    float angles[3];
    float scale;
    float color[3];
    float intensity;
    float radius;
    float inner_cone;
    float outer_cone;
    char model[kModelBytes];
    char name[kNameBytes];
    float softness;
};
struct SceneSandboxWireBlock {
    SceneSandboxWireHeader header;
    SceneSandboxWireRow rows[kMaxItems];
};
#pragma pack(pop)

static_assert(sizeof(SceneSandboxWireHeader) == kHeaderBytes, "DLYSCN01 header is 296 bytes");
static_assert(sizeof(SceneSandboxWireRow) == kRowBytes, "DLYSCN01 row is 396 bytes");
static_assert(sizeof(SceneSandboxWireBlock) == kBlockBytes && kBlockBytes == 25640,
              "DLYSCN01 block is 25640 bytes");
static_assert(offsetof(SceneSandboxWireHeader, sequence) == 8, "Seqlock sequence offset");
static_assert(offsetof(SceneSandboxWireHeader, abi) == 12, "Header ABI offset");
static_assert(offsetof(SceneSandboxWireHeader, flags) == 16, "Header flags offset");
static_assert(offsetof(SceneSandboxWireHeader, count) == 20, "Header count offset");
static_assert(offsetof(SceneSandboxWireHeader, selected) == 24, "Header selected offset");
static_assert(offsetof(SceneSandboxWireHeader, capacity) == 28, "Header capacity offset");
static_assert(offsetof(SceneSandboxWireHeader, reserved) == 32, "Header reserved offset");
static_assert(offsetof(SceneSandboxWireHeader, cache_dir) == 36, "Header cache dir offset");
static_assert(offsetof(SceneSandboxWireRow, uid) == 0, "Row uid offset");
static_assert(offsetof(SceneSandboxWireRow, flags) == 4, "Row flags offset");
static_assert(offsetof(SceneSandboxWireRow, library_index) == 8, "Row library offset");
static_assert(offsetof(SceneSandboxWireRow, light_type) == 12, "Row light type offset");
static_assert(offsetof(SceneSandboxWireRow, position) == 16, "Row position offset");
static_assert(offsetof(SceneSandboxWireRow, angles) == 28, "Row angles offset");
static_assert(offsetof(SceneSandboxWireRow, scale) == 40, "Row scale offset");
static_assert(offsetof(SceneSandboxWireRow, color) == 44, "Row color offset");
static_assert(offsetof(SceneSandboxWireRow, intensity) == 56, "Row intensity offset");
static_assert(offsetof(SceneSandboxWireRow, radius) == 60, "Row radius offset");
static_assert(offsetof(SceneSandboxWireRow, inner_cone) == 64, "Row inner cone offset");
static_assert(offsetof(SceneSandboxWireRow, outer_cone) == 68, "Row outer cone offset");
static_assert(offsetof(SceneSandboxWireRow, model) == 72, "Row model offset");
static_assert(offsetof(SceneSandboxWireRow, name) == 328, "Row name offset");
static_assert(offsetof(SceneSandboxWireRow, softness) == 392, "Row softness offset");

struct Item {
    std::uint32_t uid = 0;
    std::uint32_t flags = 0;
    std::uint32_t library_index = 0;
    std::uint32_t light_type = 0;
    float position[3]{};
    float angles[3]{};
    float scale = 1;
    float color[3]{};
    float intensity = 0;
    float radius = 0;
    float inner_cone = 0;
    float outer_cone = 0;
    float softness = 0;
    char model[kModelBytes]{};
    char wire_model[kModelBytes]{};
    char name[kNameBytes]{};
    bool is_light = false;
    // DLYLGT01 (barn-backed lights): the vertical barn-door softness
    // (kSoftYLinked follows `softness`) and the luminaire scale. The defaults
    // keep every desc bit-identical when the block is absent.
    float soft_y = kSoftYLinked;
    float luminaire_scale = 1.0f;
    float fog_height_falloff = 0.25f;
    // DLYLGT02 (Stage + Replay light mounts, per-light hero isolation, beam haze).
    std::uint8_t mount_mode = 0;
    std::uint8_t lock_on_mode = 0;
    std::uint8_t mount_anchor = 2;
    std::uint8_t lock_anchor = 2;
    std::uint8_t isolation_mode = 0;
    std::uint8_t haze_flags = 0;
    std::uint32_t mount_target_uid = 0;
    std::uint32_t lock_target_uid = 0;
    std::uint32_t isolation_target_uid = 0;
    float mount_offset[3]{};
    float orbit_speed_deg = 0.0f;
    float mount_lag = 0.0f;
    float haze_intensity = 0.65f;
    float haze_scatter_g = 0.55f;
    float haze_falloff = 1.2f;

    bool visible() const noexcept { return (flags & kRowVisible) != 0; }
    bool cast_shadows() const noexcept { return (flags & kRowShadows) != 0; }
    bool include_in_players() const noexcept { return (flags & kRowPlayers) != 0; }
    bool has_model() const noexcept { return model[0] != '\0'; }
    bool rig() const noexcept { return (flags & kRowRig) != 0; }
    bool plume() const noexcept { return (flags & kRowPlume) != 0; }
    bool fog_volume() const noexcept { return (flags & kRowFogVolume) != 0; }
    bool custom_mesh() const noexcept { return (flags & kRowCustomMesh) != 0; }
    bool text3d() const noexcept { return custom_mesh() && library_index == kText3dIndex; }
    bool volumetric_fog() const noexcept { return (flags & kRowVolumetricFog) != 0; }
    bool attach_camera() const noexcept { return (flags & kRowAttachCamera) != 0; }
    bool natural_falloff() const noexcept { return (flags & kRowNaturalFalloff) != 0; }
    bool hero_isolation() const noexcept {
        return is_light && ((flags & kRowHeroIsolationLight) != 0 || isolation_mode != 0);
    }
    bool beam_haze() const noexcept { return is_light && (haze_flags & 1u) != 0; }
};

struct Config {
    std::uint32_t sequence = 0;
    std::uint32_t flags = 0;
    std::uint32_t selected = kAllSelected;
    std::uint32_t count = 0;
    std::uint32_t rejected = 0;
    bool active = false;
    bool prewarmed = false;
    std::array<char, kCacheDirBytes> cache_dir{};
    std::array<Item, kMaxItems> items{};

    const Item* find(std::uint32_t uid) const noexcept {
        for (std::uint32_t index = 0; index < count; ++index)
            if (items[index].uid == uid)
                return &items[index];
        return nullptr;
    }
};

// Header validation only: magic, ABI, even sequence, capacity, count, selection,
// flags and the NUL-terminated cache directory.
bool valid_header(const SceneSandboxWireHeader& header) noexcept;

bool decode(const SceneSandboxWireBlock& block, Config& out) noexcept;
bool decode(const void* bytes, std::size_t size, Config& out) noexcept;

bool decode_row(const SceneSandboxWireRow& row, Item& out, const char** error = nullptr) noexcept;

// ----- DLYLGT01: barn light extension ------------------------------------------
// Editor -> native, in the sandbox page between DLYSCN01 (25,640) and the
// status tail (28,672): per light uid an independent vertical softness and a
// luminaire scale. DLYSCN01 (ABI 2, 25,640 bytes) is unchanged; an absent or
// invalid block (or a light without a row) keeps the legacy values.
//   header <8sI2H>  magic "DLYLGT01", sequence, abi=1, count
//   row    <I3f>    uid, soft_y (-1 linked), luminaire_scale, reserved = 0
inline constexpr char kLightExtMagic[8] = {'D', 'L', 'Y', 'L', 'G', 'T', '0', '1'};
inline constexpr std::uint16_t kLightExtAbi = 1;
inline constexpr std::size_t kLightExtPageOffset = 25664;
#pragma pack(push, 1)
struct LightExtHeader {
    char magic[8];
    std::uint32_t sequence;
    std::uint16_t abi;
    std::uint16_t count;
};
struct LightExtRow {
    std::uint32_t uid;
    float soft_y;
    float luminaire_scale;
    float reserved;
};
struct LightExtBlock {
    LightExtHeader header;
    LightExtRow rows[kMaxItems];
};
#pragma pack(pop)
static_assert(sizeof(LightExtHeader) == 16 && sizeof(LightExtRow) == 16 &&
                  sizeof(LightExtBlock) == 1040,
              "DLYLGT01 is a 16-byte header plus 64 16-byte rows");
static_assert(offsetof(LightExtHeader, sequence) == 8, "DLYLGT01 seqlock offset");
static_assert(kLightExtPageOffset >= kBlockBytes &&
                  kLightExtPageOffset + sizeof(LightExtBlock) <= 28672,
              "DLYLGT01 sits between DLYSCN01 and the sandbox status tail");
// Apply a published DLYLGT01 block to the decoded lights of `config` (by uid).
// False (config untouched) for a bad header; a bad row, an unknown uid or a
// row on a non-light is skipped.
bool apply_light_ext(const LightExtBlock& block, Config& config) noexcept;

bool normalize_vmdl_source_path(std::string_view path, std::string& out) noexcept;
bool normalize_vmdl_source_path(std::string_view path, char (&out)[kModelBytes]) noexcept;

// Source (pitch, yaw, roll) degrees + position + scale. The first 32 bytes are
// exactly the engine CTransform (pos[3], scale, quat[4]); matrix is the scaled
// row-major 3x4 (rows forward/left/up, column 3 translation) the mesh system
// writes to obj + 0x30.
struct Transform {
    float position[3]{};
    float scale = 1;
    float quat[4]{};
    float matrix[3][4]{};
    float forward[3]{};
};
static_assert(offsetof(Transform, quat) == 16, "CTransform quat offset");
static_assert(offsetof(Transform, matrix) == kEngineTransformBytes, "CTransform prefix size");

bool build_transform(const Item& item, Transform& out) noexcept;
// Write the row-major 3x4 as the 48 bytes the mesh system reads at obj + 0x30.
bool write_matrix3x4(const Transform& transform, unsigned char* out) noexcept;

// Static-prop CSceneObject flags (SHADOW_RE_NOTES.md). The client model entity
// creates every scene object with type flags 0x4100000001; its EF_NOSHADOW sync
// (client 0xC70E57..0xC70ECA, fed by the "disableshadows" input at 0xAB0A0E)
// clears or sets bit 38 (0x4000000000) in [obj+0x98] and calls
// SyncSceneObjectFlags (scene slot 141). Shadow-depth views (map sun CSM and
// every dynamic light) only collect objects that carry that bit.
// Object flags ([obj+0x90]) for a model-entity scene object: client
// 0x18C5820..0x18C583E passes 0x2000000000 (+8 for one model class) to
// MeshSystem001 slot 19. Bit 37 makes the per-frame visibility walk
// (scene 0xF1921) stamp [obj+0xB0], as for every client prop.
inline constexpr std::uint64_t kPropObjectFlags = 0x2000000000ULL;
inline constexpr std::uint64_t kPropTypeFlagsBase = 0x0100000001ULL;
inline constexpr std::uint64_t kPropTypeCastShadows = 0x4000000000ULL;
inline constexpr std::uint64_t kPropTypeFlags = kPropTypeFlagsBase | kPropTypeCastShadows;
static_assert(kPropTypeFlags == 0x4100000001ULL, "client model-entity type flags");
// Type flags for a new prop, and the live [obj+0x98] rewrite for a toggle that
// leaves every other engine-owned bit untouched.
constexpr std::uint64_t prop_type_flags(bool cast_shadows) noexcept {
    return cast_shadows ? kPropTypeFlags : kPropTypeFlagsBase;
}
constexpr std::uint64_t apply_prop_shadow_flag(std::uint64_t type_flags,
                                               bool cast_shadows) noexcept {
    return cast_shadows ? (type_flags | kPropTypeCastShadows)
                        : (type_flags & ~kPropTypeCastShadows);
}

// Scene object flags [obj+0x90]: bit 1 is the draw switch. Clearing it hides
// the mesh in every view (main, barn shadow and drop-shadow tile), and the
// client's drop-shadow update deletes the decal of an owner without it.
inline constexpr std::uint64_t kObjectFlagVisible = 0x2ULL;
constexpr std::uint64_t apply_object_visible_flag(std::uint64_t object_flags,
                                                  bool visible) noexcept {
    return visible ? (object_flags | kObjectFlagVisible) : (object_flags & ~kObjectFlagVisible);
}

// Citadel drop shadow (SHADOW_RE_NOTES.md §6). Lightmapped streets never
// receive dynamic-light shadow maps; the only ground darkening under a runtime
// object is the client's CShadowDecalSceneObject. The client update (0x651FB0
// on 6891) lazily creates it (scene slot 11 with these type flags, owner at
// decal +0xF0), marks the owner with bit 56 and re-fits the decal box whenever
// the owner's +0x30 matrix changes; the destroy (0x651F00) clears bit 56 and
// deletes it.
inline constexpr std::uint64_t kDropShadowOwnerBit = 1ULL << 56;
inline constexpr std::uint64_t kDropShadowDecalTypeFlags = 0x0080100000000000ULL;
inline constexpr std::int32_t kDropShadowNoLimit = 0x7FFFFFFF;

enum class DropShadowAction : std::uint8_t { Keep, Update, Destroy };

constexpr DropShadowAction drop_shadow_action(bool supported, bool spawned_prop, bool visible,
                                              bool cast_shadows, bool has_decal) noexcept {
    if (supported && spawned_prop && visible && cast_shadows)
        return DropShadowAction::Update;
    return has_decal ? DropShadowAction::Destroy : DropShadowAction::Keep;
}

// Receiver band of a refit decal (SHADOW_RE_NOTES.md §6.5/§6.6). With f =
// min(origin z, ground) the decal stores the planes [f-36, f, origin,
// origin+18]: it darkens only receivers whose height lies in that band (fading
// in over the lower 36 u and out over the upper 18 u). The silhouette itself is
// the owner drawn by an ortho tile camera looking down the near-vertical
// r_citadel_drop_shadow_direction, so a receiver inside the band gets the
// shadow exactly under the object. A shadow therefore looks detached only when
// the object hovers above the street: the band then reaches the ground, but the
// eye sees the ground patch under the object, not the object's base.
inline constexpr float kDropShadowBandBelow = 36.0f;
inline constexpr float kDropShadowBandAbove = 18.0f;
inline constexpr float kDropShadowEngineGround = 3.402823466e+38f;
inline constexpr float kDropShadowBaseSlack = 24.0f;
inline constexpr float kDropShadowMaxBaseDepth = 512.0f;

struct DropShadowBand {
    float fade_low, floor, origin, fade_high;
};

constexpr float drop_shadow_ground(float origin_z, float base_z) noexcept {
    const float depth = origin_z - base_z;
    if (depth != depth || !(depth > kDropShadowBaseSlack) || depth > kDropShadowMaxBaseDepth)
        return kDropShadowEngineGround;
    return base_z;
}

// The planes the client refit writes to decal +0x13C for (origin, ground).
constexpr DropShadowBand drop_shadow_band(float origin_z, float ground) noexcept {
    const float floor = ground < origin_z ? ground : origin_z;
    return {floor - kDropShadowBandBelow, floor, origin_z, origin_z + kDropShadowBandAbove};
}

constexpr bool drop_shadow_reaches(const DropShadowBand& band, float receiver_z) noexcept {
    return receiver_z >= band.fade_low && receiver_z <= band.fade_high;
}

inline constexpr float kDropShadowMaxBoxExtent = 2048.0f;

constexpr bool expand_drop_shadow_box(float box_mins[3], float box_maxs[3],
                                      const float posed_mins[3],
                                      const float posed_maxs[3]) noexcept {
    auto finite = [](float v) noexcept { return v == v && v > -1e30f && v < 1e30f; };
    for (int i = 0; i < 3; ++i) {
        if (!finite(box_mins[i]) || !finite(box_maxs[i]) || !finite(posed_mins[i]) ||
            !finite(posed_maxs[i]) || box_mins[i] > box_maxs[i] || posed_mins[i] > posed_maxs[i])
            return false;
    }
    const float height = posed_maxs[2] - posed_mins[2];
    const float raw_margin = 0.25f * height;
    const float margin = raw_margin < 12.0f ? 12.0f : (raw_margin > 64.0f ? 64.0f : raw_margin);
    float next_mins[2]{box_mins[0], box_mins[1]};
    float next_maxs[2]{box_maxs[0], box_maxs[1]};
    bool grew = false;
    for (int i = 0; i < 2; ++i) {
        const float lo = posed_mins[i] - margin;
        const float hi = posed_maxs[i] + margin;
        if (lo < next_mins[i]) {
            next_mins[i] = lo;
            grew = true;
        }
        if (hi > next_maxs[i]) {
            next_maxs[i] = hi;
            grew = true;
        }
        if (!finite(next_mins[i]) || !finite(next_maxs[i]) ||
            next_maxs[i] - next_mins[i] > kDropShadowMaxBoxExtent)
            return false;
    }
    if (!grew)
        return false;
    box_mins[0] = next_mins[0];
    box_mins[1] = next_mins[1];
    box_maxs[0] = next_maxs[0];
    box_maxs[1] = next_maxs[1];
    return true;
}

// Reviewed CShadowDecalSceneObject layout offsets (builds 6891..6912+).
// +0xF0 owner CSceneObject*, +0xFC..+0x110 box1 world projection volume,
// +0x12C cached owner matrix hash, +0x130 dirty re-render byte.
inline constexpr std::size_t kDecalOwner = 0xF0;
inline constexpr std::size_t kDecalBox1Mins = 0xFC;
inline constexpr std::size_t kDecalBox1Maxs = 0x108;
inline constexpr std::size_t kDecalTransformHash = 0x12C;
inline constexpr std::size_t kDecalDirty = 0x130;
inline constexpr std::size_t kDropUpdateOffsetScanBytes = 0x450;

// Verify that a reviewed client drop_update function body references all five
// CShadowDecalSceneObject field offsets (including the 0x12C -> 0x130 hash/dirty
// pair) before enabling direct decal box/dirty patches.
bool drop_update_offsets_sane(const unsigned char* body, std::size_t size) noexcept;

// Validate live CShadowDecalSceneObject fields before patching box1, the
// cached transform hash, or the dirty byte. Fails closed if an offset drifted
// onto non-boolean or out-of-bounds memory.
bool drop_shadow_decal_sane(const float box_mins[3], const float box_maxs[3],
                            std::uint8_t dirty_byte, const float* owner_mins = nullptr,
                            const float* owner_maxs = nullptr) noexcept;

// CLightObjectDesc shadow fields (SHADOW_RE_NOTES.md). CLightBinner::AddLight
// (scenesystem 0x1B6EF0) reads +0x3D each frame from the light's embedded desc,
// so a live toggle needs no re-create. +0x74 is the baked shadow channel: 0xFF
// means dynamic-only; any other value routes the light to a baked channel and
// requests a shadow map even when +0x3D is 0. +0x40/+0x44 are the shadow map
// size; the binner keeps max(x, y) and falls back to 1024 when both are 0.
inline constexpr std::size_t kLightDescShadowWidth = 0x40;
inline constexpr std::size_t kLightDescShadowHeight = 0x44;
inline constexpr std::size_t kLightDescShadowChannel = 0x74;
inline constexpr std::uint8_t kLightShadowChannelDynamic = 0xFFu;
inline constexpr std::int32_t kLightShadowResolution = 1024;
// Ortho/barn aperture (CLightObjectDesc +0x84/+0x88). The client copies
// m_flOrthoLightWidth/Height (light component +0xCC/+0xD0) here for type 4
// (client 0xA22A51..0xA22A73) and sizes the shadow map from their aspect.
// A zero aperture lights nothing.
inline constexpr std::size_t kLightDescOrthoWidth = 0x84;
inline constexpr std::size_t kLightDescOrthoHeight = 0x88;
inline constexpr float kLightApertureMin = 8.0f;
inline constexpr float kLightApertureMax = 8192.0f;
inline constexpr std::int32_t kLightShadowResolutionMin = 64;

struct LightAperture {
    float width = 0;
    float height = 0;
    std::int32_t shadow_width = kLightShadowResolution;
    std::int32_t shadow_height = kLightShadowResolution;
};
LightAperture light_aperture(std::uint32_t wire_type, float radius, float inner_cone,
                             float outer_cone) noexcept;

// Wire light type (0..4) -> engine CLightObjectDesc type (1..5); 0 when unknown.
std::uint8_t engine_light_type(std::uint32_t wire_type) noexcept;

bool build_light_desc(const Item& item, unsigned char* out) noexcept;
// Pure fallback for client.dll CLightObjectDesc::Normalize: cos(outer),
// cos(inner), cos(min(outer, 89.9)), 1/(outer_cos - inner_cos), the final linear
// color, the basis direction (negated for directional) and the +0xD0 flag bits.
void normalize_light_desc(unsigned char* desc) noexcept;

// ----- CSceneBarnLightObject (SHADOW_RE_NOTES.md §5) ------------------------
// Deadlock's lightmapped world shader samples dynamic shadow maps only from
// barn lights (light_omni2 / light_barn), never from a CreateLightObject light.
// Spot, omni and barn rows therefore become CSceneBarnLightObjects:
//   * scene slot 37 CreateBarnLightObject(desc, world) (0xD3690) copies one
//     0x12C-byte CBarnLightObjectDesc_t to obj+0x110 (copy helper 0x8EE10);
//   * the desc is light-local (projection looks down local +X); the world
//     transform is the unscaled matrix3x4 at obj+0x30, followed by the bounds
//     refresh 0x4E670 (desc vtable slot 14, 0xD1BA0). Slot 37 refreshes before
//     any matrix exists, which is why a new barn light only lights a tiny
//     hotspot until its bounds are refreshed once;
//   * cast shadows and the frustum count are int attributes in the object's
//     attribute block ([obj+0xC0]+0x110, read by the barn binner 0x1B5490 with
//     defaults castshadows = 1, count = 1).
// generate_omni2_descs() is a port of the client's light_omni2 desc generator
// (client 6889 0x22E1150), checked field by field against the real function.
inline constexpr std::size_t kBarnDescBytes = 0x12C;
inline constexpr std::size_t kMaxBarnFrusta = 6;
inline constexpr std::size_t kBarnDescColor = 0xB4;
inline constexpr std::size_t kBarnDescCookie = 0xC4;
inline constexpr std::size_t kBarnDescFlags = 0xED;
// Attribute block: CUtlStringToken-keyed int table, 12 inline keys at +0x00,
// values at +0x30, overflow node list at +0x68.
inline constexpr std::size_t kBarnAttributeIntTable = 0x110;
inline constexpr std::size_t kAttributeInlineSlots = 12;
inline constexpr std::size_t kAttributeValues = 0x30;
inline constexpr std::size_t kAttributeOverflow = 0x68;
inline constexpr std::uint32_t kBarnAttrCastShadows = 0xDEE74B50u;
inline constexpr std::uint32_t kBarnAttrFrustumCount = 0xFD982DCBu;
// Type flags the client rewrites on every barn object (client 0x139DA42):
// 0x40 = no volumetric fog, bit 7 = bounce light, bit 22 = baked direct light.
inline constexpr std::uint64_t kBarnTypeNoFog = 0x40;
inline constexpr std::uint64_t kBarnTypeBounce = 0x80;
inline constexpr std::uint64_t kBarnTypeBakedDirect = 1ULL << 22;
// Inverse-square normalisation at 100 units, as light_omni2 (client 0x138FA9C)
// and the legacy CLightObjectDesc path, so saved scenes keep their brightness.
inline constexpr float kBarnIntensityScale = 10000.0f;
inline constexpr float kBarnSkirt = 0.1f;
inline constexpr float kBarnNear = 1.0f;

bool uses_barn_light(std::uint32_t wire_type) noexcept;

// light_omni2 generator. `outer`/`inner` are cone half-angles in degrees (180
// for an omni). With shadows a cone up to 45 degrees is one frustum, up to 135
// five, else six cube faces; without shadows it is one bounding box. Returns
// the desc count (0 on invalid input).
// `size_y` is the luminaire (source) radius at +0xE8 (header.cone[2]); 0 is a
// point source, the legacy output.
std::uint32_t generate_omni2_descs(const float color[3], bool cast_shadows, float range,
                                   float outer, float inner, float skirt,
                                   unsigned char (*out)[kBarnDescBytes], float size_y = 0.0f,
                                   float luminaire_scale = 1.0f) noexcept;
inline float clamp_luminaire_scale(float scale) noexcept {
    if (!std::isfinite(scale))
        return 1.0f;
    return std::clamp(scale, kLuminaireScaleMin, kLuminaireScaleMax);
}
// Rectangular projector: one light_omni2 face-0 frustum whose horizontal and
// vertical half-angles are independent and whose cone falloff is flat.
// `softness` > 0 feathers the barn doors (+0xA0 Soft X); `soft_y` feathers
// +0xA4 on its own (kSoftYLinked follows `softness`); 0 keeps a side hard.
// `luminaire_scale` is +0x9C (kBarnDescLuminaireScale, 1 = legacy).
bool generate_barn_projector_desc(const float color[3], float range, float half_width,
                                  float half_height, float skirt, unsigned char* out,
                                  float softness = 0.0f, float soft_y = kSoftYLinked,
                                  float luminaire_scale = 1.0f) noexcept;

inline constexpr float kSoftSkirtMax = 0.90f;
inline constexpr float kSoftLuminaireShare = 0.12f;
inline constexpr float kSoftLuminaireMax = 32.0f;
inline constexpr float kSoftSpotBlend = 1.0f;
inline constexpr float kSoftBarnEdgeMin = 0.02f;
inline constexpr float kSoftBarnEdgeMax = 0.9999999f;
inline float clamp_softness(float softness) noexcept {
    // NaN fails both comparisons and reads as 0.
    return softness > 0.0f ? (softness < 1.0f ? softness : 1.0f) : 0.0f;
}
inline float barn_skirt(float softness) noexcept {
    const float s = clamp_softness(softness);
    return s > 0.0f ? kBarnSkirt + s * (kSoftSkirtMax - kBarnSkirt) : kBarnSkirt;
}
inline float luminaire_size(float softness, float range) noexcept {
    const float s = clamp_softness(softness);
    if (!(s > 0.0f) || !(range > 0.0f))
        return 0.0f;
    const float reach = range * kSoftLuminaireShare;
    return s * (reach < kSoftLuminaireMax ? reach : kSoftLuminaireMax);
}
inline constexpr float kSoftReflectionSoftness = 0.85f;
inline constexpr float kSoftReflectionIntensityCap = 1.5f;
inline float soft_reflection_intensity(float intensity) noexcept {
    if (!(intensity > 0.0f))
        return 0.0f;
    return intensity < kSoftReflectionIntensityCap ? intensity : kSoftReflectionIntensityCap;
}

// Barn-door feather written to +0xA0/+0xA4 while softness > 0.
inline float barn_edge_softness(float softness) noexcept {
    const float edge = 1.0f - clamp_softness(softness);
    return edge < kSoftBarnEdgeMin ? kSoftBarnEdgeMin
                                   : (edge > kSoftBarnEdgeMax ? kSoftBarnEdgeMax : edge);
}
inline float spot_soft_inner(float inner, float softness) noexcept {
    const float s = clamp_softness(softness);
    return s > 0.0f ? inner * (1.0f - s * kSoftSpotBlend) : inner;
}
// Directional / ortho CLightObjectDesc falloff (+0x20): 1 (legacy) .. 3.
inline float directional_falloff(float softness) noexcept {
    return 1.0f + clamp_softness(softness) * 2.0f;
}

struct BarnLight {
    std::uint32_t count = 0;
    bool cast_shadows = false;
    bool volumetric_fog = false;
    float matrix[3][4]{};       // obj+0x30, unscaled
    std::array<std::array<unsigned char, kBarnDescBytes>, kMaxBarnFrusta> descs{};
};
bool build_barn_light(const Item& item, BarnLight& out) noexcept;

// Shadow maps a light row asks the engine for: 0 for a hidden row, a row with
// Cast shadows off, a prop or an invalid row; directional / ortho one
// CLightObjectDesc map (+0x3D); spot / omni / barn their shadowed barn frusta.
// Every light type follows the same kRowShadows bit through this one rule.
std::uint32_t light_shadow_maps(const Item& item) noexcept;
// Inspector tooltip for the Cast shadows toggle of a wire light type.
const char* light_shadow_hint(std::uint32_t wire_type) noexcept;

inline constexpr std::uint32_t kShadowBudgetMaps = 32;
inline constexpr std::uint32_t kShadowBudgetWarm = 24;
struct ShadowBudget {
    std::uint32_t total = 0;
    std::uint32_t spot = 0, barn = 0, omni = 0, directional = 0;
    std::uint32_t lights = 0;
    std::uint32_t shadowed = 0;
};
ShadowBudget scene_shadow_budget(const Item* items, std::size_t count) noexcept;
std::uint32_t scene_shadow_maps(const Item* items, std::size_t count) noexcept;

// --- Modal transform helpers (Scene viewport) ---------------------------------
// Trackball rotate (R, R): orientation as a unit quaternion so incremental
// drags compose without gimbal lock. `angles` are Source pitch / yaw / roll
// degrees; axes are world vectors.
struct Quat {
    double w = 1, x = 0, y = 0, z = 0;
};
Quat quat_from_angles(const double angles[3]) noexcept;
bool angles_from_quat(const Quat& q, double out[3]) noexcept;
Quat quat_axis_angle(const std::array<double, 3>& axis, double degrees) noexcept;
Quat quat_multiply(const Quat& a, const Quat& b) noexcept;
Quat quat_normalized(const Quat& q) noexcept;
inline constexpr double kTrackballDegreesPerPixel = 0.5;
bool trackball_rotate(Quat& q, const std::array<double, 3>& view_up,
                      const std::array<double, 3>& view_right, double dx, double dy,
                      double degrees_per_px) noexcept;

// Ctrl surface snap while moving: the object's origin lands on the surface
// point `hit` under the cursor. Unlocked (`axis_lock` -1) it takes the whole
// point; an X / Y / Z lock only takes that component (locked to Z it matches
// the surface height) and keeps the rest of `base`. Without a hit, or for
// non-finite input, it returns false and `out` = `base`; results stay within
// +/- kPositionLimit.
bool surface_snap_position(const double base[3], const double* hit, int axis_lock,
                           double out[3]) noexcept;

// The inspector's Position X / Y / Z sliders. The fine track spans
// +/- kPositionSliderRange; once the published value lies outside it (an
// object out in the outer lanes) the track widens to reach
// kPositionSliderRange past that value, so a drag moves it from where it is
// instead of jumping back inside +/- 4096. Typing and readout scrubs reach
// the wire limit through position_entry.
inline constexpr float kPositionSliderRange = 4096.0f;
struct PositionSliderSpan {
    float low = -kPositionSliderRange;
    float high = kPositionSliderRange;
};
inline PositionSliderSpan position_slider_span(double published) noexcept {
    PositionSliderSpan span;
    if (!std::isfinite(published))
        return span;
    const double value = std::clamp(published, -double(kPositionLimit), double(kPositionLimit));
    if (std::abs(value) <= double(kPositionSliderRange))
        return span;
    span.low =
        float(std::max(-double(kPositionLimit), std::min(-double(kPositionSliderRange),
                                                         value - double(kPositionSliderRange))));
    span.high =
        float(std::min(double(kPositionLimit), std::max(double(kPositionSliderRange),
                                                        value + double(kPositionSliderRange))));
    return span;
}
// A typed or scrubbed position is free of the fine track but kept inside
// +/- kPositionLimit (what the transform action accepts), so the field never
// snaps back to the old value without a reason; non-finite input keeps `saved`.
inline float position_entry(float typed, double saved) noexcept {
    if (!std::isfinite(typed))
        return std::isfinite(saved) ? std::clamp(float(saved), -kPositionLimit, kPositionLimit)
                                    : 0.0f;
    return std::clamp(typed, -kPositionLimit, kPositionLimit);
}

// scenesystem 0x8EE10: copy a desc, keeping the destination's +0xED bits 2..7.
void copy_barn_desc(unsigned char* destination, const unsigned char* source) noexcept;
// Write an int attribute into the inline table of an attribute block. Never
// allocates: fails when the key is absent and all 12 inline slots are used,
// or when the block already has overflow nodes.
bool set_inline_int_attribute(unsigned char* table, std::uint32_t key,
                              std::int32_t value) noexcept;
constexpr std::uint64_t barn_type_flags(std::uint64_t type_flags,
                                        bool volumetric_fog = false) noexcept {
    return (type_flags & ~(kBarnTypeNoFog | kBarnTypeBounce | kBarnTypeBakedDirect)) |
           (volumetric_fog ? 0ULL : kBarnTypeNoFog);
}

bool spawnable(const Item& item) noexcept;

inline constexpr float kPlumeBandReach = 2.5f;
inline constexpr float kPlumeBandMin = 64.0f;
bool build_directional_emitter(const Item& item, float local_floor_z,
                               env::DirectionalEmitter& out) noexcept;
std::uint32_t collect_plume_emitters(const Config& config, env::DirectionalEmitter* out,
                                     std::uint32_t capacity) noexcept;

bool build_fog_volume(const Item& item, fog::FogVolume& out) noexcept;
std::uint32_t collect_fog_volumes(const Config& config, fog::FogVolume* out,
                                  std::uint32_t capacity) noexcept;
std::uint32_t collect_fog_scatter_lights(const Config& config, fog::StageLightScatter* out,
                                         std::uint32_t capacity) noexcept;
inline void rebase_emitter_floor(env::DirectionalEmitter& emitter, float floor_z) noexcept {
    if (!(floor_z == floor_z) || floor_z < -kPositionLimit || floor_z > kPositionLimit)
        return;
    emitter.height_min -= floor_z;
    emitter.height_max -= floor_z;
}

// Camera-mounted lights (B-05): resolve a light's camera-local offset (forward,
// right, up) and local (pitch, yaw, roll) against the rendered camera pose
// (pos[3], angles[3]) into Source world coordinates. Returns false if non-finite.
bool resolve_camera_attached_light(Item& item, const double cam_pos[3],
                                   const double cam_angles[3]) noexcept;

bool apply_drag_override(Config& config, std::uint32_t uid, const float position[3],
                         const float angles[3], float scale) noexcept;

// `[CSceneObject + 0xD8]` owner handle for a spawned row. The engine's "no
// entity" constant is 0xFFFFFFFF (0 is a valid handle), and every Dolly object
// defaults to it so dolly_player_capture's owner_is_player never classifies it
// into the Players matte. A row with include_in_players receives a known
// target, or else the reserved kSandboxPlayersOwner, which owner_is_player
// accepts before any entity lookup. 0xFFFFFFFE is never a live entity handle:
// the entity resolvers reject it like 0xFFFFFFFF (index 0x7ffe is unused).
inline constexpr std::uint32_t kNoOwner = 0xFFFFFFFFu;
inline constexpr std::uint32_t kSandboxPlayersOwner = 0xFFFFFFFEu;
std::uint32_t owner_handle(const Item& item, std::uint32_t player_handle) noexcept;

enum class LiveState : std::uint32_t { Pending = 0, Spawned = 1, Failed = 2 };

struct LiveItem {
    std::uint32_t uid = 0;
    std::uint32_t flags = 0;
    std::uint32_t light_type = 0;
    float position[3]{};
    float angles[3]{};
    float scale = 1;
    float color[3]{};
    float intensity = 0;
    float radius = 0;
    float inner_cone = 0;
    float outer_cone = 0;
    float softness = 0;
    float soft_y = kSoftYLinked;
    float luminaire_scale = 1.0f;
    char model[kModelBytes]{};
    bool is_light = false;
    LiveState state = LiveState::Pending;
};

struct Plan {
    bool world_reset = false;
    std::uint32_t rejected = 0;
    std::size_t delete_count = 0;
    std::uint32_t deletes[kMaxItems]{};
    std::size_t create_count = 0;
    std::uint32_t creates[kMaxItems]{};
    std::size_t transform_count = 0;
    std::uint32_t transforms[kMaxItems]{};
    std::size_t light_count = 0;
    std::uint32_t lights[kMaxItems]{};
    std::size_t flags_count = 0;
    std::uint32_t flags[kMaxItems]{};

    bool empty() const noexcept {
        return !delete_count && !create_count && !transform_count && !light_count &&
               !flags_count;
    }
};

Plan reconcile(const Config& desired, const LiveItem* live, std::size_t live_count,
               std::uint32_t live_world_generation, std::uint32_t world_generation) noexcept;

// --- Debounced shadow-light move refresh --------------------------------------
// Moving or reshaping a shadow-casting Stage light in-place can leave stale or
// dark shadow-atlas tiles until the engine light handle is recreated. Waiting
// kShadowRefreshDebounceSeconds after the last transform/geometry change (and
// never firing mid-drag or mid-playback) refreshes the shadow atlas cleanly
// without flicker during drags or slider scrubs.
inline constexpr double kShadowRefreshDebounceSeconds = 0.150;

struct ShadowRefreshState {
    bool pending = false;
    double deadline_s = 0.0;
};

// Whether a light row is eligible for a debounced shadow-atlas respawn.
bool light_needs_shadow_refresh(const Item& item) noexcept;

bool light_shadow_geometry_changed(const LiveItem& live, const Item& desired) noexcept;

// Arm or postpone a light's debounced shadow refresh deadline.
void arm_shadow_refresh(ShadowRefreshState& state, double now_s,
                        double delay_s = kShadowRefreshDebounceSeconds) noexcept;

// Cancel any pending debounced shadow refresh.
void clear_shadow_refresh(ShadowRefreshState& state) noexcept;

bool advance_shadow_refresh(ShadowRefreshState& state, double now_s, bool dragging_light,
                            bool suppress_playback,
                            double delay_s = kShadowRefreshDebounceSeconds) noexcept;

}

namespace dolly {
using SceneSandboxConfig = scene_sandbox::Config;
using SceneSandboxItem = scene_sandbox::Item;
using SceneSandboxLiveItem = scene_sandbox::LiveItem;
using SceneSandboxPlan = scene_sandbox::Plan;
using SceneSandboxTransform = scene_sandbox::Transform;
using SceneSandboxWireHeader = scene_sandbox::SceneSandboxWireHeader;
using SceneSandboxWireRow = scene_sandbox::SceneSandboxWireRow;
using SceneSandboxWireBlock = scene_sandbox::SceneSandboxWireBlock;
}
