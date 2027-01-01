// Hermetic unit tests for Interactive Map Pieces & Click-to-Mute Map Lamps runtime
// (dolly_map_edit_runtime_win.cpp): build-6965 vtable filtering, CSceneWorld static
// and dynamic table scanning, 6-frustum BarnLight grouping/muting/drift-reenforce,
// CSceneLightObject muting, PBR probe/envmap preservation, camera depth-occluded
// picking, multi-part owner grouping, skinned CSceneAnimatableObject bone transforms,
// and hide-only CAggregateSceneObject enforcement.

#include "dolly_map_edit_runtime.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {

using namespace dolly::map_edit_runtime;
namespace mw = dolly::map_edit_wire;

// Build-6965 probe & envmap vtable RVAs that MUST NEVER be mutated by All lights off
// (muting them breaks PBR metallic reflections on cars, lightposts, and props).
constexpr std::uintptr_t kVtableLightProbeVolumeObject = 0x61AF60;
constexpr std::uintptr_t kVtableFarfieldProbeVolumeObject = 0x61AF80;
constexpr std::uintptr_t kVtableEnvMapObject = 0x61AFA0;

void require(bool cond, const char* msg) {
    if (!cond)
        throw std::runtime_error(msg);
}

struct alignas(16) FakeBoundsBlock {
    float mins[3]{};
    float pad0 = 0.0f;
    float maxs[3]{};
    float pad1 = 0.0f;
};

struct alignas(16) FakeSceneObject {
    unsigned char raw[0x300]{};
    FakeBoundsBlock bounds{};

    void init(std::uintptr_t vtable, void* world, const float pos[3], const float bmin[3],
              const float bmax[3], std::uint32_t owner = kNoOwner) {
        std::memset(raw, 0, sizeof(raw));
        bounds = FakeBoundsBlock{};
        for (int a = 0; a < 3; ++a) {
            bounds.mins[a] = bmin[a];
            bounds.maxs[a] = bmax[a];
        }
        *reinterpret_cast<std::uintptr_t*>(raw + 0x00) = vtable;
        *reinterpret_cast<FakeBoundsBlock**>(raw + kObjectBoundsBlock) = &bounds;
        float mat[3][4]{
            {1.0f, 0.0f, 0.0f, pos[0]},
            {0.0f, 1.0f, 0.0f, pos[1]},
            {0.0f, 0.0f, 1.0f, pos[2]},
        };
        std::memcpy(raw + kObjectPropMatrix, mat, sizeof(mat));
        *reinterpret_cast<std::uint64_t*>(raw + kObjectFlags) = kObjectFlagVisible;
        *reinterpret_cast<std::uint64_t*>(raw + kObjectTypeFlags) = 0x10ULL;
        raw[kObjectRenderByte] = 0x01;
        *reinterpret_cast<void**>(raw + kObjectWorld) = world;
        *reinterpret_cast<std::uint32_t*>(raw + kObjectOwner) = owner;
    }

    void attach_bones(float (*bones)[3][4], std::int32_t count) {
        *reinterpret_cast<std::int32_t*>(raw + kObjectBoneCount) = count;
        *reinterpret_cast<void**>(raw + kObjectBones) = bones;
    }

    void read_pos(float out[3]) const {
        float mat[3][4]{};
        std::memcpy(mat, raw + kObjectPropMatrix, sizeof(mat));
        out[0] = mat[0][3];
        out[1] = mat[1][3];
        out[2] = mat[2][3];
    }

    std::uint64_t object_flags() const {
        return *reinterpret_cast<const std::uint64_t*>(raw + kObjectFlags);
    }
    std::uint64_t type_flags() const {
        return *reinterpret_cast<const std::uint64_t*>(raw + kObjectTypeFlags);
    }
    std::uint8_t render_byte() const { return raw[kObjectRenderByte]; }
};

struct alignas(16) FakeWorldEntry {
    float mins[3]{};
    float pad0 = 0.0f;
    float maxs[3]{};
    float pad1 = 0.0f;
    std::uint64_t type_flags = 0;
    void* obj = nullptr;
};
static_assert(sizeof(FakeWorldEntry) == kWorldListEntryStride);

struct alignas(16) FakeSceneWorld {
    unsigned char raw[0x100]{};

    void set_list(std::size_t list_off, FakeWorldEntry* entries, std::uint32_t count) {
        *reinterpret_cast<std::uint32_t*>(raw + list_off + kWorldListCountOff) = count;
        *reinterpret_cast<void**>(raw + list_off + kWorldListPtrOff) = entries;
    }
};

static int gSyncFlagsCalls = 0;
static int gLightBoundsCalls = 0;
static int gSetBoundsCalls = 0;

void __fastcall fake_sync_flags(void*, void*) { ++gSyncFlagsCalls; }
void __fastcall fake_light_bounds(void*) { ++gLightBoundsCalls; }
void __fastcall fake_set_bounds(void*, void* obj, const float* mins, const float* maxs) {
    ++gSetBoundsCalls;
    auto* f = static_cast<FakeSceneObject*>(obj);
    for (int a = 0; a < 3; ++a) {
        f->bounds.mins[a] = mins[a];
        f->bounds.maxs[a] = maxs[a];
    }
}

void test_world_scan_vtable_filter_and_picking() {
    reset_for_test();
    constexpr std::uintptr_t kBase = 0x7FF600000000ULL;
    set_scene_module_base(kBase);

    FakeSceneWorld world{};

    // 1. Static prop inside a baked architecture chunk (<= 24k HU diag),
    //    plus a zero-object_flags static prop (matching InitSceneObject),
    //    plus a clutter prop with null bounds_block using inline world entry AABB.
    FakeSceneObject prop{};
    const float prop_pos[3]{200.0f, 0.0f, 40.0f};
    const float prop_min[3]{180.0f, -20.0f, 0.0f};
    const float prop_max[3]{220.0f, 20.0f, 80.0f};
    prop.init(kBase + kVtableSceneObject, &world, prop_pos, prop_min, prop_max);

    FakeSceneObject zero_flag_prop{};
    const float zf_pos[3]{320.0f, 0.0f, 40.0f};
    const float zf_min[3]{300.0f, -20.0f, 0.0f};
    const float zf_max[3]{340.0f, 20.0f, 80.0f};
    zero_flag_prop.init(kBase + kVtableSceneObject, &world, zf_pos, zf_min, zf_max);
    *reinterpret_cast<std::uint64_t*>(zero_flag_prop.raw + kObjectFlags) = 0ULL;

    FakeSceneObject clutter_prop{};
    const float cl_pos[3]{500.0f, -300.0f, 50.0f};
    const float cl_min[3]{480.0f, -320.0f, 20.0f};
    const float cl_max[3]{520.0f, -280.0f, 80.0f};
    clutter_prop.init(kBase + kVtableClutterObject, &world, cl_pos, cl_min, cl_max);
    *reinterpret_cast<void**>(clutter_prop.raw + kObjectBoundsBlock) = nullptr;
    *reinterpret_cast<std::uint64_t*>(clutter_prop.raw + kObjectFlags) = 0ULL;

    FakeSceneObject arch{};
    const float arch_pos[3]{0.0f, 0.0f, 0.0f};
    const float arch_min[3]{100.0f, -6000.0f, -100.0f};
    const float arch_max[3]{10000.0f, 6000.0f, 2000.0f};
    arch.init(kBase + kVtableAggregateObject, &world, arch_pos, arch_min, arch_max);
    *reinterpret_cast<std::uint64_t*>(arch.raw + kObjectFlags) = 0ULL;

    // 2. Invisible proxy / volume / decal / envmap objects that MUST be rejected.
    FakeSceneObject rt_proxy{}, ao_proxy{}, sdf_proxy{}, decal_proxy{}, envmap_proxy{},
        disabled_prop{};
    const float pmin[3]{185.0f, -15.0f, 10.0f};
    const float pmax[3]{215.0f, 15.0f, 70.0f};
    rt_proxy.init(kBase + 0x612158ULL, &world, prop_pos, pmin, pmax);
    ao_proxy.init(kBase + 0x6125F0ULL, &world, prop_pos, pmin, pmax);
    sdf_proxy.init(kBase + 0x614BE8ULL, &world, prop_pos, pmin, pmax);
    decal_proxy.init(kBase + 0x614150ULL, &world, prop_pos, pmin, pmax);
    envmap_proxy.init(kBase + kVtableEnvMapObject, &world, prop_pos, pmin, pmax);
    disabled_prop.init(kBase + kVtableSceneObject, &world, prop_pos, pmin, pmax);
    *reinterpret_cast<std::uint64_t*>(disabled_prop.raw + kObjectTypeFlags) |=
        kObjectTypeDisabledBit;

    // 3. One dynamic 6-frustum BarnLight omni lamp + one baseline zero-color BarnLight.
    FakeSceneObject barn_faces[6]{};
    const float lamp_pos[3]{400.0f, 100.0f, 220.0f};
    const float lmin[3]{144.0f, -156.0f, -36.0f};
    const float lmax[3]{656.0f, 356.0f, 476.0f};
    const float warm_col[3]{8000.0f, 6500.0f, 4200.0f};
    for (int f = 0; f < 6; ++f) {
        float jitter_pos[3]{lamp_pos[0] + float(f) * 0.25f, lamp_pos[1], lamp_pos[2]};
        barn_faces[f].init(kBase + kVtableBarnLightObject, &world, jitter_pos, lmin, lmax);
        std::memcpy(barn_faces[f].raw + kObjectBarnDesc + kBarnDescColor, warm_col,
                    sizeof(warm_col));
        barn_faces[f].raw[kObjectBarnDesc + kBarnDescFlags] = kBarnFlagLit;
    }
    FakeSceneObject dark_barn{};
    dark_barn.init(kBase + kVtableBarnLightObject, &world, lamp_pos, lmin, lmax);

    // 4. One CSceneLightObject.
    FakeSceneObject scene_light{};
    const float sl_pos[3]{400.0f, -200.0f, 180.0f};
    const float sl_min[3]{200.0f, -400.0f, 0.0f};
    const float sl_max[3]{600.0f, 0.0f, 380.0f};
    const float sl_col[3]{1.5f, 1.2f, 0.9f};
    scene_light.init(kBase + kVtableLightObject, &world, sl_pos, sl_min, sl_max);
    std::memcpy(scene_light.raw + kObjectLightDesc + kLightDescColor, sl_col, sizeof(sl_col));
    scene_light.raw[kObjectLightDesc + kLightDescCastShadows] = 1;
    scene_light.raw[kObjectLightCastShadows] = 1;
    scene_light.raw[kObjectLightDesc + kLightDescContrib0 + 0] = 1;
    scene_light.raw[kObjectLightDesc + kLightDescContrib0 + 1] = 1;
    scene_light.raw[kObjectLightDesc + kLightDescContrib0 + 2] = 1;

    FakeWorldEntry static_entries[10]{};
    static_entries[0].obj = &prop;
    static_entries[1].obj = &arch;
    static_entries[2].obj = &rt_proxy;
    static_entries[3].obj = &ao_proxy;
    static_entries[4].obj = &sdf_proxy;
    static_entries[5].obj = &decal_proxy;
    static_entries[6].obj = &envmap_proxy;
    static_entries[7].obj = &disabled_prop;
    static_entries[8].obj = &zero_flag_prop;
    static_entries[9].obj = &clutter_prop;
    for (int a = 0; a < 3; ++a) {
        static_entries[9].mins[a] = cl_min[a];
        static_entries[9].maxs[a] = cl_max[a];
    }
    world.set_list(kWorldStaticList, static_entries, 10);

    FakeWorldEntry dynamic_entries[8]{};
    for (int f = 0; f < 6; ++f)
        dynamic_entries[f].obj = &barn_faces[f];
    dynamic_entries[6].obj = &dark_barn;
    dynamic_entries[7].obj = &scene_light;
    world.set_list(kWorldDynamicList, dynamic_entries, 8);

    observe_scene_object(&prop, kNoOwner, 50000u);
    mw::Config empty_cfg{};
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    scan_scene_world(&world, 0u);

    const auto st = status();
    require(st.observed_pieces == 4,
            "vtable allowlist + zero-flag static + inline-bounds mesh builder + arch must accept 4");
    require(st.observed_lamps == 2,
            "6-frustum BarnLight must group into 1 lamp + 1 CSceneLightObject (envmap excluded)");

    // Picking through both prop and enclosing arch must pick prop first.
    const float ray_origin[3]{0.0f, 0.0f, 40.0f};
    const float ray_to_prop[3]{1.0f, 0.0f, 0.0f};
    const float depth_prop[3]{180.0f, 0.0f, 40.0f};
    PickedCandidate cand{};
    require(pick_piece_ray(ray_origin, ray_to_prop, true, depth_prop, cand),
            "pick_piece_ray should hit static prop after high-frame observe + world scan");
    require(cand.scene_object == &prop && cand.piece_class == kPieceStaticProp && cand.movable,
            "individual prop must beat enclosing architecture chunk and report movable=true");

    // Picking CClutterSceneObject (null bounds_block, inline world entry AABB) must succeed.
    const float ray_to_cl[3]{500.0f, -300.0f, 10.0f};
    const float depth_cl[3]{500.0f, -300.0f, 50.0f};
    PickedCandidate cl_cand{};
    require(pick_piece_ray(ray_origin, ray_to_cl, true, depth_cl, cl_cand),
            "CClutterSceneObject with inline world entry AABB must be pickable");
    require(cl_cand.scene_object == &clutter_prop && cl_cand.piece_class == kPieceClutter &&
                cl_cand.movable,
            "CClutterSceneObject hit must classify as movable kPieceClutter");

    // Picking open architecture away from prop must hit the architecture chunk and mark hide-only.
    const float ray_to_arch[3]{1.0f, 0.6f, 0.2f};
    const float depth_arch[3]{800.0f, 480.0f, 200.0f};
    PickedCandidate arch_cand{};
    require(pick_piece_ray(ray_origin, ray_to_arch, true, depth_arch, arch_cand),
            "architecture chunk (object_flags==0) must be pickable via surface depth hit");
    require(arch_cand.scene_object == &arch && arch_cand.piece_class == kPieceArchitecture &&
                !arch_cand.movable && !is_piece_movable(arch_cand.piece_key),
            "baked CAggregateSceneObject hit must report movable=false (hide only)");

    // Hide the prop -> kObjectTypeDisabledBit + render hidden bit + clear visible bit.
    gSyncFlagsCalls = 0;
    mw::Config cfg{};
    cfg.count = 1;
    cfg.rows[0].uid = 1;
    cfg.rows[0].kind = mw::kKindPiece;
    cfg.rows[0].piece_key = cand.piece_key;
    cfg.rows[0].hidden = true;
    for (int a = 0; a < 3; ++a) {
        cfg.rows[0].orig_pos[a] = cand.orig_pos[a];
        cfg.rows[0].orig_size[a] = cand.orig_size[a];
    }
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require((prop.type_flags() & kObjectTypeDisabledBit) != 0,
            "hidden map piece must set bit 60 in type_flags");
    require((prop.object_flags() & kObjectFlagVisible) == 0,
            "hidden map piece must clear visible flag");
    require((prop.render_byte() & kObjectRenderHiddenBit) != 0,
            "hidden map piece must set render hidden bit");
    require(gSyncFlagsCalls == 1, "hidden map piece must call SyncSceneObjectFlags");

    // While front prop is hidden, picking with depth on zero_flag_prop passes through to it.
    const float depth_zf[3]{300.0f, 0.0f, 40.0f};
    PickedCandidate behind_cand{};
    require(pick_piece_ray(ray_origin, ray_to_prop, true, depth_zf, behind_cand),
            "pick_piece_ray should hit zero_flag_prop behind hidden front prop");
    require(behind_cand.scene_object == &zero_flag_prop,
            "hidden prop must not block picking zero-object_flags static prop behind it");

    // Restore prop -> original bits restored cleanly.
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require(prop.type_flags() == 0x10ULL && prop.object_flags() == kObjectFlagVisible &&
                prop.render_byte() == 0x01,
            "restored map piece must recover exact original flags");

    // Snapshot visible lamps -> both grouped BarnLight and CSceneLightObject visible.
    const float cam_pos[3]{0.0f, 0.0f, 200.0f};
    const float cam_ang[3]{0.0f, 0.0f, 0.0f};
    VisibleLamp visible[8]{};
    const std::size_t vn =
        snapshot_visible_lamps(cam_pos, cam_ang, 90.0f, 1920.0f, 1080.0f, 8192.0f, visible, 8);
    require(vn == 2, "both live map lamps must appear in snapshot_visible_lamps");

    // Mute both lamps simultaneously.
    gSyncFlagsCalls = 0;
    gLightBoundsCalls = 0;
    mw::Config mute_cfg{};
    mute_cfg.count = 2;
    for (std::size_t i = 0; i < 2; ++i) {
        auto& r = mute_cfg.rows[i];
        r.uid = std::uint32_t(10 + i);
        r.kind = mw::kKindLamp;
        r.piece_key = visible[i].piece_key;
        r.hidden = true;
        for (int a = 0; a < 3; ++a) {
            r.orig_pos[a] = visible[i].pos[a];
            r.orig_size[a] = visible[i].radius;
        }
    }
    sync_desired_with_generation(&mute_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);

    for (int f = 0; f < 6; ++f) {
        float c[3]{1.0f, 1.0f, 1.0f};
        std::memcpy(c, barn_faces[f].raw + kObjectBarnDesc + kBarnDescColor, sizeof(c));
        require((barn_faces[f].type_flags() & kObjectTypeDisabledBit) != 0,
                "every BarnLight frustum must have bit 60 set when muted");
        require(c[0] == 0.0f && c[1] == 0.0f && c[2] == 0.0f,
                "every BarnLight frustum must zero RGB color when muted");
        require((barn_faces[f].raw[kObjectBarnDesc + kBarnDescFlags] & kBarnFlagLit) == 0,
                "every BarnLight frustum must clear kBarnFlagLit when muted");
    }
    require(gLightBoundsCalls == 6, "all 6 BarnLight frusta must refresh bounds on mute");
    require(gSyncFlagsCalls == 7, "6 BarnLight frusta + 1 CSceneLightObject must sync flags");

    {
        float c[3]{1.0f, 1.0f, 1.0f};
        std::memcpy(c, scene_light.raw + kObjectLightDesc + kLightDescColor, sizeof(c));
        require((scene_light.type_flags() & kObjectTypeDisabledBit) != 0,
                "muted CSceneLightObject must set bit 60");
        require(c[0] == 0.0f && c[1] == 0.0f && c[2] == 0.0f,
                "muted CSceneLightObject must zero RGB color");
        require(scene_light.raw[kObjectLightDesc + kLightDescCastShadows] == 0 &&
                    scene_light.raw[kObjectLightCastShadows] == 0 &&
                    scene_light.raw[kObjectLightDesc + kLightDescContrib0] == 0,
                "muted CSceneLightObject must zero shadows and contrib flags");
    }

    scan_scene_world(&world, 0u);
    const std::size_t vn_muted =
        snapshot_visible_lamps(cam_pos, cam_ang, 90.0f, 1920.0f, 1080.0f, 8192.0f, visible, 8);
    require(vn_muted == 2 && visible[0].muted && visible[1].muted,
            "muted lamps must stay visible in lamp overlay with muted=true after world rescan");

    // Simulate client tick re-enabling face 3 of the BarnLight -> next sync must re-enforce mute.
    std::memcpy(barn_faces[3].raw + kObjectBarnDesc + kBarnDescColor, warm_col, sizeof(warm_col));
    barn_faces[3].raw[kObjectBarnDesc + kBarnDescFlags] = kBarnFlagLit;
    sync_desired_with_generation(&mute_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    {
        float c[3]{1.0f, 1.0f, 1.0f};
        std::memcpy(c, barn_faces[3].raw + kObjectBarnDesc + kBarnDescColor, sizeof(c));
        require(c[0] == 0.0f && c[1] == 0.0f && c[2] == 0.0f &&
                    (barn_faces[3].raw[kObjectBarnDesc + kBarnDescFlags] & kBarnFlagLit) == 0,
                "drift re-enforcement must immediately re-mute a modified BarnLight frustum");
    }

    // Unmute both lamps -> every frustum and CSceneLightObject recovers exact original state.
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    for (int f = 0; f < 6; ++f) {
        float c[3]{};
        std::memcpy(c, barn_faces[f].raw + kObjectBarnDesc + kBarnDescColor, sizeof(c));
        require(barn_faces[f].type_flags() == 0x10ULL &&
                    barn_faces[f].raw[kObjectBarnDesc + kBarnDescFlags] == kBarnFlagLit &&
                    std::fabs(c[0] - warm_col[0]) < 1e-3f &&
                    std::fabs(c[1] - warm_col[1]) < 1e-3f &&
                    std::fabs(c[2] - warm_col[2]) < 1e-3f,
                "unmuted BarnLight must restore color, flags, and type_flags on all 6 frusta");
    }
    {
        float c[3]{};
        std::memcpy(c, scene_light.raw + kObjectLightDesc + kLightDescColor, sizeof(c));
        require(scene_light.type_flags() == 0x10ULL &&
                    scene_light.raw[kObjectLightDesc + kLightDescCastShadows] == 1 &&
                    scene_light.raw[kObjectLightCastShadows] == 1 &&
                    scene_light.raw[kObjectLightDesc + kLightDescContrib0] == 1 &&
                    std::fabs(c[0] - sl_col[0]) < 1e-3f,
                "unmuted CSceneLightObject must restore color, shadows, contrib, and type_flags");
    }

    reset_for_test();
}

struct alignas(16) FakeConVar {
    unsigned char raw[0x80]{};

    void init(const char* name, std::uint8_t val) {
        std::memset(raw, 0, sizeof(raw));
        *reinterpret_cast<const char**>(raw + kConVarNameOff) = name;
        raw[kConVarValueByteOff] = val;
    }

    std::uint8_t value() const { return raw[kConVarValueByteOff]; }
};

void test_all_lights_off_preserves_probes_envmaps_and_dolly_lights() {
    reset_for_test();
    constexpr std::uintptr_t kBase = 0x7FF600000000ULL;
    set_scene_module_base(kBase);

    FakeConVar baked_cv{}, stationary_cv{}, sun_cv{}, wrong_cv{};
    baked_cv.init("sc_disable_baked_lighting", 0u);
    stationary_cv.init("lb_enable_stationary_lights", 1u);
    sun_cv.init("lb_enable_sunlight", 1u);
    wrong_cv.init("unrelated_cvar", 0u);
    void* baked_slot = &baked_cv;
    void* stationary_slot = &stationary_cv;
    void* sun_slot = &sun_cv;
    void* wrong_slot = &wrong_cv;

    // First verify fail-closed name guard rejects mismatched ConVar slot.
    set_light_cvar_slots_for_test(&wrong_slot, &stationary_slot, &sun_slot);

    FakeSceneWorld world{};
    FakeSceneObject map_barn[6]{};
    FakeSceneObject map_scene_light{};
    FakeSceneObject dolly_own_barn{};
    FakeSceneObject light_probe{}, farfield_probe{}, envmap{};

    const float pos_a[3]{300.0f, 50.0f, 180.0f};
    const float pos_b[3]{450.0f, -80.0f, 200.0f};
    const float pos_dolly[3]{200.0f, 200.0f, 200.0f};
    const float lmin[3]{0.0f, -200.0f, 0.0f};
    const float lmax[3]{600.0f, 300.0f, 400.0f};
    const float col_a[3]{5000.0f, 4000.0f, 3000.0f};
    const float col_b[3]{2.0f, 1.5f, 1.0f};
    const float col_dolly[3]{9000.0f, 9000.0f, 9000.0f};

    for (int f = 0; f < 6; ++f) {
        map_barn[f].init(kBase + kVtableBarnLightObject, &world, pos_a, lmin, lmax);
        std::memcpy(map_barn[f].raw + kObjectBarnDesc + kBarnDescColor, col_a, sizeof(col_a));
        map_barn[f].raw[kObjectBarnDesc + kBarnDescFlags] = kBarnFlagLit;
    }
    map_scene_light.init(kBase + kVtableLightObject, &world, pos_b, lmin, lmax);
    std::memcpy(map_scene_light.raw + kObjectLightDesc + kLightDescColor, col_b, sizeof(col_b));
    map_scene_light.raw[kObjectLightDesc + kLightDescCastShadows] = 1;
    map_scene_light.raw[kObjectLightCastShadows] = 1;
    map_scene_light.raw[kObjectLightDesc + kLightDescContrib0] = 1;

    dolly_own_barn.init(kBase + kVtableBarnLightObject, &world, pos_dolly, lmin, lmax);
    std::memcpy(dolly_own_barn.raw + kObjectBarnDesc + kBarnDescColor, col_dolly, sizeof(col_dolly));
    dolly_own_barn.raw[kObjectBarnDesc + kBarnDescFlags] = kBarnFlagLit;

    light_probe.init(kBase + kVtableLightProbeVolumeObject, &world, pos_a, lmin, lmax);
    farfield_probe.init(kBase + kVtableFarfieldProbeVolumeObject, &world, pos_a, lmin, lmax);
    envmap.init(kBase + kVtableEnvMapObject, &world, pos_a, lmin, lmax);
    *reinterpret_cast<std::uint64_t*>(light_probe.raw + kObjectFlags) = 0x85000ULL;
    *reinterpret_cast<std::uint64_t*>(farfield_probe.raw + kObjectFlags) = 0x80085000ULL;
    *reinterpret_cast<std::uint64_t*>(envmap.raw + kObjectFlags) = 0xA1000ULL;

    void* excluded[1]{&dolly_own_barn};
    set_dolly_owned_objects(excluded, 1);

    FakeWorldEntry stat[3]{};
    stat[0].obj = &light_probe;
    stat[1].obj = &farfield_probe;
    stat[2].obj = &envmap;
    world.set_list(kWorldStaticList, stat, 3);

    FakeWorldEntry dyn[8]{};
    for (int f = 0; f < 6; ++f)
        dyn[f].obj = &map_barn[f];
    dyn[6].obj = &map_scene_light;
    dyn[7].obj = &dolly_own_barn;
    world.set_list(kWorldDynamicList, dyn, 8);

    mw::Config cfg{};
    cfg.all_lights_off = true;
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require(wrong_cv.value() == 0u && !status().baked_lighting_disabled,
            "fail-closed ConVar name check must NEVER mutate a mismatched ConVar");

    // Wire verified ConVar slots and re-sync.
    set_light_cvar_slots_for_test(&baked_slot, &stationary_slot, &sun_slot);
    scan_scene_world(&world, 0u);
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);

    // Baked lightmaps disabled + stationary & sunlight disabled.
    require(baked_cv.value() == 1u && stationary_cv.value() == 0u && sun_cv.value() == 0u &&
                status().baked_lighting_disabled,
            "All lights off must disable baked lightmaps, stationary map lights, and sunlight");

    // Direct map lights are muted.
    for (int f = 0; f < 6; ++f) {
        float c[3]{1.0f, 1.0f, 1.0f};
        std::memcpy(c, map_barn[f].raw + kObjectBarnDesc + kBarnDescColor, sizeof(c));
        require((map_barn[f].type_flags() & kObjectTypeDisabledBit) != 0 &&
                    c[0] == 0.0f && (map_barn[f].raw[kObjectBarnDesc + kBarnDescFlags] & kBarnFlagLit) == 0,
                "All lights off must mute every map BarnLight frustum");
    }
    {
        float c[3]{1.0f, 1.0f, 1.0f};
        std::memcpy(c, map_scene_light.raw + kObjectLightDesc + kLightDescColor, sizeof(c));
        require((map_scene_light.type_flags() & kObjectTypeDisabledBit) != 0 && c[0] == 0.0f,
                "All lights off must mute map CSceneLightObject");
    }

    // Dolly's own light AND all PBR envmaps MUST stay completely untouched, while
    // diffuse LightProbeVolume / FarfieldProbeVolume ambient bounce volumes ARE muted.
    {
        float c[3]{};
        std::memcpy(c, dolly_own_barn.raw + kObjectBarnDesc + kBarnDescColor, sizeof(c));
        require((dolly_own_barn.type_flags() & kObjectTypeDisabledBit) == 0 &&
                    std::fabs(c[0] - col_dolly[0]) < 1e-3f &&
                    dolly_own_barn.raw[kObjectBarnDesc + kBarnDescFlags] == kBarnFlagLit,
                "All lights off must NEVER mute Dolly-owned Stage lights");
    }
    require((light_probe.type_flags() & kObjectTypeDisabledBit) != 0 &&
                (farfield_probe.type_flags() & kObjectTypeDisabledBit) != 0,
            "All lights off must mute diffuse LPV and Farfield probe bounce volumes");
    require(envmap.type_flags() == 0x10ULL && envmap.object_flags() == 0xA1000ULL,
            "All lights off must NEVER touch CEnvMapSceneObject cubemaps (protects metal PBR props)");

    // Drift on face 2 while All lights off is ON gets re-muted automatically.
    std::memcpy(map_barn[2].raw + kObjectBarnDesc + kBarnDescColor, col_a, sizeof(col_a));
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    {
        float c[3]{1.0f, 1.0f, 1.0f};
        std::memcpy(c, map_barn[2].raw + kObjectBarnDesc + kBarnDescColor, sizeof(c));
        require(c[0] == 0.0f, "All lights off must re-enforce drift on bulk-muted frusta");
    }

    // Toggle All lights off back OFF -> every map light, probe, AND all 3 lighting ConVars restore cleanly.
    cfg.all_lights_off = false;
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require(baked_cv.value() == 0u && stationary_cv.value() == 1u && sun_cv.value() == 1u &&
                !status().baked_lighting_disabled,
            "Restoring All lights off must recover baked lightmaps, stationary lights, and sunlight");
    require(light_probe.type_flags() == 0x10ULL && light_probe.object_flags() == 0x85000ULL &&
                farfield_probe.type_flags() == 0x10ULL &&
                farfield_probe.object_flags() == 0x80085000ULL &&
                envmap.type_flags() == 0x10ULL && envmap.object_flags() == 0xA1000ULL,
            "Restoring All lights off must restore diffuse LPV/Farfield probes while keeping envmaps intact");
    for (int f = 0; f < 6; ++f) {
        float c[3]{};
        std::memcpy(c, map_barn[f].raw + kObjectBarnDesc + kBarnDescColor, sizeof(c));
        require((map_barn[f].type_flags() & kObjectTypeDisabledBit) == 0 &&
                    map_barn[f].raw[kObjectBarnDesc + kBarnDescFlags] == kBarnFlagLit &&
                    std::fabs(c[0] - col_a[0]) < 1e-3f,
                "Restoring All lights off must recover all 6 BarnLight frusta");
    }
    {
        float c[3]{};
        std::memcpy(c, map_scene_light.raw + kObjectLightDesc + kLightDescColor, sizeof(c));
        require((map_scene_light.type_flags() & kObjectTypeDisabledBit) == 0 &&
                    std::fabs(c[0] - col_b[0]) < 1e-3f,
                "Restoring All lights off must recover map CSceneLightObject");
    }

    // Re-enable All lights off, then simulate world destruction -> ConVars MUST still restore!
    cfg.all_lights_off = true;
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require(baked_cv.value() == 1u && sun_cv.value() == 0u,
            "ConVars must re-apply on second toggle");
    on_world_destroyed(&world);
    require(baked_cv.value() == 0u && stationary_cv.value() == 1u && sun_cv.value() == 1u &&
                !status().baked_lighting_disabled,
            "on_world_destroyed must always restore process-global lighting ConVars");
    reset_for_test();
}

void test_depth_occluded_camera_collision_picking() {
    reset_for_test();
    constexpr std::uintptr_t kBase = 0x7FF600000000ULL;
    set_scene_module_base(kBase);

    FakeSceneWorld world{};

    // Enclosing room box (camera stands inside at (0,0,50), diag > 1200 HU) -> must be rejected on ray.
    FakeSceneObject enclosing_room{};
    const float room_pos[3]{0.0f, 0.0f, 0.0f};
    const float room_min[3]{-1500.0f, -1500.0f, -200.0f};
    const float room_max[3]{1500.0f, 1500.0f, 1500.0f};
    enclosing_room.init(kBase + kVtableAggregateObject, &world, room_pos, room_min, room_max);

    // Near wall at X = [200..240] (baked architecture).
    FakeSceneObject near_wall{};
    const float wall_pos[3]{220.0f, 0.0f, 50.0f};
    const float wall_min[3]{200.0f, -150.0f, 0.0f};
    const float wall_max[3]{240.0f, 150.0f, 200.0f};
    near_wall.init(kBase + kVtableAggregateObject, &world, wall_pos, wall_min, wall_max);

    // Prop hidden behind the wall at X = [800..840].
    FakeSceneObject occluded_prop{};
    const float occ_pos[3]{820.0f, 0.0f, 50.0f};
    const float occ_min[3]{800.0f, -30.0f, 0.0f};
    const float occ_max[3]{840.0f, 30.0f, 100.0f};
    occluded_prop.init(kBase + kVtableSceneObject, &world, occ_pos, occ_min, occ_max);

    // Distant prop halfway across the map at Y = 4200 HU (pure +Y, clear of near_wall, beyond kMaxRayPickDistHU).
    FakeSceneObject far_prop{};
    const float far_pos[3]{0.0f, 4200.0f, 50.0f};
    const float far_min[3]{-20.0f, 4180.0f, 0.0f};
    const float far_max[3]{20.0f, 4220.0f, 100.0f};
    far_prop.init(kBase + kVtableSceneObject, &world, far_pos, far_min, far_max);

    // Visible front prop at Y = -300, X = 350.
    FakeSceneObject side_prop{};
    const float sp_pos[3]{350.0f, -300.0f, 50.0f};
    const float sp_min[3]{330.0f, -320.0f, 0.0f};
    const float sp_max[3]{370.0f, -280.0f, 100.0f};
    side_prop.init(kBase + kVtableSceneObject, &world, sp_pos, sp_min, sp_max);

    FakeWorldEntry entries[5]{};
    entries[0].obj = &enclosing_room;
    entries[1].obj = &near_wall;
    entries[2].obj = &occluded_prop;
    entries[3].obj = &far_prop;
    entries[4].obj = &side_prop;
    world.set_list(kWorldStaticList, entries, 5);

    mw::Config empty_cfg{};
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    scan_scene_world(&world, 0u);

    const float origin[3]{0.0f, 0.0f, 50.0f};
    const float dir_x[3]{1.0f, 0.0f, 0.0f};

    // 1. With depth hit on the near wall at X=200: must pick near_wall, NEVER occluded_prop at 800.
    const float depth_wall[3]{200.0f, 0.0f, 50.0f};
    PickedCandidate c1{};
    require(pick_piece_ray(origin, dir_x, true, depth_wall, c1),
            "depth hit on near wall must pick the near wall");
    require(c1.scene_object == &near_wall && !c1.movable,
            "depth occlusion must prevent picking occluded prop behind near wall");

    // 2. Without depth: nearer wall (200 HU) must still beat far occluded prop (800 HU).
    PickedCandidate c2{};
    require(pick_piece_ray(origin, dir_x, false, nullptr, c2),
            "ray pick without depth must still hit front-most near wall");
    require(c2.scene_object == &near_wall,
            "nearer architecture wall must beat prop far behind it without depth");

    // 3. Depth hit on an untrackable solid wall at X=120 (in front of everything): must return false
    //    rather than punching through to near_wall (200) or occluded_prop (800).
    //    (Remove enclosing_room first to confirm clean rejection when nothing contains X=120.)
    FakeWorldEntry no_room[4]{};
    no_room[0].obj = &near_wall;
    no_room[1].obj = &occluded_prop;
    no_room[2].obj = &far_prop;
    no_room[3].obj = &side_prop;
    reset_for_test();
    set_scene_module_base(kBase);
    world.set_list(kWorldStaticList, no_room, 4);
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    scan_scene_world(&world, 0u);

    const float depth_blocker[3]{120.0f, 0.0f, 50.0f};
    PickedCandidate c3{};
    require(!pick_piece_ray(origin, dir_x, true, depth_blocker, c3),
            "camera collision depth hit at 120 HU must block picking objects behind it at 200+ HU");

    // 4. Stale off-ray depth hit (left over from previous frame at Y=+500) must be ignored so ray
    //    picks side_prop cleanly along ray_to_side!
    const float ray_to_side[3]{350.0f, -300.0f, 0.0f};
    const float stale_depth[3]{200.0f, 500.0f, 50.0f};
    PickedCandidate c4{};
    require(pick_piece_ray(origin, ray_to_side, true, stale_depth, c4),
            "stale off-ray depth hit must fall back cleanly to ray pick");
    require(c4.scene_object == &side_prop, "stale off-ray depth hit must not steal pick");

    // 5. Distant prop beyond kMaxRayPickDistHU (3072 HU) must be ignored on depth-less ray.
    const float ray_to_far[3]{0.0f, 1.0f, 0.0f};
    PickedCandidate c5{};
    require(!pick_piece_ray(origin, ray_to_far, false, nullptr, c5),
            "depth-less ray pick must reject distant props beyond kMaxRayPickDistHU");

    // 6. Front visible prop (at X=350, Y=-300 -> dist ~461 HU) MUST still be picked even when
    //    the 1-pixel GPU depth probe slipped past its edge onto a background wall at dist ~1500 HU!
    const float bg_depth[3]{1135.0f, -973.0f, 50.0f};
    PickedCandidate c6{};
    require(pick_piece_ray(origin, ray_to_side, true, bg_depth, c6),
            "front visible prop must NEVER be rejected when GPU depth slips to far wall behind it");
    require(c6.scene_object == &side_prop,
            "front visible prop must win over far background depth hit");

    // 7. High-FPS frame advance (+5000 frames without rescan) must NEVER expire world-scanned objects.
    observe_scene_object(&side_prop, kNoOwner, 100000u);
    PickedCandidate c7{};
    require(pick_piece_ray(origin, dir_x, true, depth_wall, c7) && c7.scene_object == &near_wall,
            "world-scanned static pieces must stay pickable even across +5000 rendered frames");

    reset_for_test();
}

void test_individual_pieces_visible_bounds_and_skinned_bones() {
    reset_for_test();
    constexpr std::uintptr_t kBase = 0x7FF600000000ULL;
    set_scene_module_base(kBase);

    FakeSceneWorld world{};

    // Two adjacent objects sharing the same entity owner handle MUST stay individually
    // selectable (no broken owner chunking/merging), while skinned bones still move cleanly.
    constexpr std::uint32_t kSharedOwner = 0x00010000u;
    FakeSceneObject prop_a{}, prop_b{}, identity_static{};
    const float pos_a[3]{300.0f, 0.0f, 40.0f};
    const float min_a[3]{260.0f, -40.0f, 20.0f};
    const float max_a[3]{340.0f, 40.0f, 80.0f};
    const float pos_b[3]{300.0f, -120.0f, 40.0f};
    const float min_b[3]{260.0f, -160.0f, 20.0f};
    const float max_b[3]{340.0f, -80.0f, 80.0f};
    prop_a.init(kBase + kVtableAnimatableObject, &world, pos_a, min_a, max_a, kSharedOwner);
    prop_b.init(kBase + kVtableAnimatableObject, &world, pos_b, min_b, max_b, kSharedOwner);

    // Identity-matrix static CSceneObject (obj+0x30 translation == (0,0,0), world-space bounds).
    const float zero_pos[3]{0.0f, 0.0f, 0.0f};
    const float id_min[3]{420.0f, -30.0f, 10.0f};
    const float id_max[3]{480.0f, 30.0f, 90.0f};
    identity_static.init(kBase + kVtableSceneObject, &world, zero_pos, id_min, id_max);

    float bones_a[3][3][4]{};
    for (int bi = 0; bi < 3; ++bi) {
        bones_a[bi][0][0] = bones_a[bi][1][1] = bones_a[bi][2][2] = 1.0f;
        bones_a[bi][0][3] = 280.0f + float(bi) * 20.0f;
        bones_a[bi][1][3] = 0.0f;
        bones_a[bi][2][3] = 50.0f;
    }
    prop_a.attach_bones(bones_a, 3);

    // Compact baked chunk (diag < 1600 -> shows gold bounds in snapshot_visible_pieces, hide-only)
    // and giant baked chunk (diag > 1600 -> omitted from bounds overlay so viewport stays clean).
    FakeSceneObject compact_arch{}, giant_arch{};
    const float wall_pos[3]{600.0f, 200.0f, 100.0f};
    const float wall_min[3]{580.0f, 100.0f, 0.0f};
    const float wall_max[3]{620.0f, 300.0f, 200.0f};
    compact_arch.init(kBase + kVtableAggregateObject, &world, wall_pos, wall_min, wall_max);

    const float giant_min[3]{400.0f, -2000.0f, -200.0f};
    const float giant_max[3]{3400.0f, 2000.0f, 1500.0f};
    giant_arch.init(kBase + kVtableAggregateObject, &world, zero_pos, giant_min, giant_max);

    FakeWorldEntry stat_entries[3]{};
    stat_entries[0].obj = &identity_static;
    stat_entries[1].obj = &compact_arch;
    stat_entries[2].obj = &giant_arch;
    world.set_list(kWorldStaticList, stat_entries, 3);

    FakeWorldEntry dyn_entries[2]{};
    dyn_entries[0].obj = &prop_a;
    dyn_entries[1].obj = &prop_b;
    world.set_list(kWorldDynamicList, dyn_entries, 2);

    mw::Config empty_cfg{};
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    scan_scene_world(&world, 0u);

    // snapshot_visible_pieces must return the 3 movable props + 1 compact arch (sorted nearest-first)
    // and omit giant_arch so the overlay shows clean individual bounds.
    const float cam_pos[3]{0.0f, 0.0f, 50.0f};
    const float cam_ang[3]{0.0f, 0.0f, 0.0f};
    VisiblePiece vis[16]{};
    const std::size_t vn =
        snapshot_visible_pieces(cam_pos, cam_ang, 90.0f, 1920.0f, 1080.0f, 2400.0f, vis, 16);
    require(vn == 4, "snapshot_visible_pieces must return 3 movable props + 1 compact baked piece");
    require(vis[0].scene_object == &prop_a && vis[0].movable,
            "nearest visible piece must be prop_a (movable)");
    require(vis[1].scene_object == &prop_b && vis[1].movable,
            "second visible piece must be prop_b (individual, un-chunked)");
    require(vis[2].scene_object == &identity_static && vis[2].movable,
            "third visible piece must be identity_static");
    require(vis[3].scene_object == &compact_arch && !vis[3].movable,
            "fourth visible piece must be compact_arch (hide-only)");

    // Picking prop_a must select ONLY prop_a (part_count == 1, own AABB, never merged with prop_b).
    const float dir[3]{1.0f, 0.0f, 0.0f};
    const float depth_a[3]{260.0f, 0.0f, 50.0f};
    PickedCandidate pick_a{};
    require(pick_piece_ray(cam_pos, dir, true, depth_a, pick_a),
            "picking individual prop_a must succeed");
    require(pick_a.scene_object == &prop_a && pick_a.part_count == 1 && pick_a.movable,
            "prop_a must be picked individually without merging shared-owner prop_b");
    require(std::fabs(pick_a.maxs[1] - 40.0f) < 1e-3f,
            "prop_a bounds must stay its own AABB (not expanded to prop_b)");

    // Translate prop_a by (+100, +50, +25) -> prop_a + its bones move, while prop_b stays put!
    mw::Config move_cfg{};
    move_cfg.count = 2;
    {
        auto& r = move_cfg.rows[0];
        r.uid = 20;
        r.kind = mw::kKindPiece;
        r.piece_key = pick_a.piece_key;
        r.transformed = true;
        r.scale = 1.0f;
        for (int a = 0; a < 3; ++a) {
            r.orig_pos[a] = pick_a.orig_pos[a];
            r.orig_size[a] = pick_a.orig_size[a];
        }
        r.pos[0] = pick_a.orig_pos[0] + 100.0f;
        r.pos[1] = pick_a.orig_pos[1] + 50.0f;
        r.pos[2] = pick_a.orig_pos[2] + 25.0f;
    }
    // Also translate identity_static by (+50, -20, +10) around its bounds center pivot (450, 0, 50).
    {
        auto& r = move_cfg.rows[1];
        r.uid = 22;
        r.kind = mw::kKindPiece;
        r.piece_key = vis[2].piece_key;
        r.transformed = true;
        r.scale = 1.0f;
        for (int a = 0; a < 3; ++a) {
            r.orig_pos[a] = vis[2].orig_pos[a];
            r.orig_size[a] = vis[2].orig_size[a];
        }
        r.pos[0] = vis[2].orig_pos[0] + 50.0f;
        r.pos[1] = vis[2].orig_pos[1] - 20.0f;
        r.pos[2] = vis[2].orig_pos[2] + 10.0f;
    }

    sync_desired_with_generation(&move_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    float moved_a[3]{}, stay_b[3]{}, moved_id[3]{};
    prop_a.read_pos(moved_a);
    prop_b.read_pos(stay_b);
    identity_static.read_pos(moved_id);
    require(std::fabs(moved_a[0] - 400.0f) < 1e-2f && std::fabs(moved_a[1] - 50.0f) < 1e-2f &&
                std::fabs(moved_a[2] - 65.0f) < 1e-2f,
            "prop_a transform matrix must translate by (+100, +50, +25)");
    require(std::fabs(stay_b[0] - 300.0f) < 1e-2f && std::fabs(stay_b[1] + 120.0f) < 1e-2f,
            "prop_b must stay completely unmoved when prop_a is moved");
    require(std::fabs(moved_id[0] - 50.0f) < 1e-2f && std::fabs(moved_id[1] + 20.0f) < 1e-2f &&
                std::fabs(moved_id[2] - 10.0f) < 1e-2f,
            "identity-matrix static CSceneObject must translate by exact delta (+50, -20, +10)");
    for (int bi = 0; bi < 3; ++bi) {
        require(std::fabs(bones_a[bi][0][3] - (380.0f + float(bi) * 20.0f)) < 1e-2f &&
                    std::fabs(bones_a[bi][1][3] - 50.0f) < 1e-2f &&
                    std::fabs(bones_a[bi][2][3] - 75.0f) < 1e-2f,
                "skinned prop_a world-space bones must translate with prop");
    }

    // Bone drift re-enforcement.
    bones_a[0][0][3] = 280.0f;
    sync_desired_with_generation(&move_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require(std::fabs(bones_a[0][0][3] - 380.0f) < 1e-2f,
            "bone drift re-enforcement must restore transformed bone position");

    // Restore both -> exact original matrices & bones recover!
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    prop_a.read_pos(moved_a);
    identity_static.read_pos(moved_id);
    require(std::fabs(moved_a[0] - 300.0f) < 1e-2f && std::fabs(moved_id[0]) < 1e-2f &&
                std::fabs(moved_id[1]) < 1e-2f && std::fabs(moved_id[2]) < 1e-2f,
            "restoring must recover original matrices on animated and identity static props");
    for (int bi = 0; bi < 3; ++bi) {
        require(std::fabs(bones_a[bi][0][3] - (280.0f + float(bi) * 20.0f)) < 1e-2f,
                "restoring must recover exact original bone matrices");
    }

    // Baked CAggregateSceneObject: hide-only, never mutates obj+0x30.
    const float ray_wall[3]{600.0f, 200.0f, 50.0f};
    const float depth_wall[3]{580.0f, 200.0f, 100.0f};
    PickedCandidate wall_pick{};
    require(pick_piece_ray(cam_pos, ray_wall, true, depth_wall, wall_pick) && !wall_pick.movable,
            "baked wall pick must report movable=false");
    mw::Config arch_cfg{};
    arch_cfg.count = 1;
    arch_cfg.rows[0].uid = 21;
    arch_cfg.rows[0].kind = mw::kKindPiece;
    arch_cfg.rows[0].piece_key = wall_pick.piece_key;
    arch_cfg.rows[0].hidden = true;
    arch_cfg.rows[0].transformed = true;
    arch_cfg.rows[0].scale = 2.0f;
    for (int a = 0; a < 3; ++a) {
        arch_cfg.rows[0].orig_pos[a] = wall_pick.orig_pos[a];
        arch_cfg.rows[0].orig_size[a] = wall_pick.orig_size[a];
        arch_cfg.rows[0].pos[a] = wall_pick.orig_pos[a] + 500.0f;
    }
    sync_desired_with_generation(&arch_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    float wall_after[3]{};
    compact_arch.read_pos(wall_after);
    require((compact_arch.type_flags() & kObjectTypeDisabledBit) != 0,
            "baked architecture chunk must still hide cleanly");
    require(std::fabs(wall_after[0] - wall_pos[0]) < 1e-3f &&
                std::fabs(wall_after[1] - wall_pos[1]) < 1e-3f,
            "hide-only baked architecture chunk must NEVER have obj+0x30 overwritten");
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require(compact_arch.type_flags() == 0x10ULL,
            "restoring baked architecture chunk must clear disabled bit");

    reset_for_test();
}

struct CvarResolverFixture {
    FakeConVar* baked = nullptr;
    FakeConVar* stationary = nullptr;
    FakeConVar* sun = nullptr;
};
CvarResolverFixture gResolverFixture{};

std::uintptr_t test_find_cvar_data(const char* name) noexcept {
    if (!name)
        return 0;
    if (std::strcmp(name, "sc_disable_baked_lighting") == 0)
        return reinterpret_cast<std::uintptr_t>(gResolverFixture.baked);
    if (std::strcmp(name, "lb_enable_stationary_lights") == 0)
        return reinterpret_cast<std::uintptr_t>(gResolverFixture.stationary);
    if (std::strcmp(name, "lb_enable_sunlight") == 0)
        return reinterpret_cast<std::uintptr_t>(gResolverFixture.sun);
    return 0;
}

void test_cvar_resolver_callback_and_fail_closed() {
    reset_for_test();
    constexpr std::uintptr_t kBase = 0x7FF600000000ULL;
    set_scene_module_base(kBase);

    FakeConVar baked_cv{}, stationary_cv{}, sun_cv{}, wrong_cv{}, override_baked_cv{};
    baked_cv.init("sc_disable_baked_lighting", 0u);
    stationary_cv.init("lb_enable_stationary_lights", 1u);
    sun_cv.init("lb_enable_sunlight", 1u);
    wrong_cv.init("unrelated_cvar", 0u);
    override_baked_cv.init("sc_disable_baked_lighting", 0u);

    FakeSceneWorld world{};
    mw::Config cfg{};
    cfg.all_lights_off = true;

    // 1. Fail-closed: resolver returning a ConVar with a mismatched name must NOT mutate it.
    gResolverFixture = {&wrong_cv, &stationary_cv, &sun_cv};
    set_cvar_resolver(&test_find_cvar_data);
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require(wrong_cv.value() == 0u && !status().baked_lighting_disabled,
            "cvar resolver must fail closed on mismatched ConVar name");
    require(stationary_cv.value() == 0u && sun_cv.value() == 0u,
            "valid ConVars returned by cvar resolver must still toggle cleanly");

    // Restore before switching baked pointer.
    cfg.all_lights_off = false;
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require(stationary_cv.value() == 1u && sun_cv.value() == 1u,
            "cvar resolver restore must recover stationary & sunlight ConVars");

    // 2. All 3 ConVars resolved via FindCvarDataFn callback (no hardcoded slot RVAs touched).
    gResolverFixture = {&baked_cv, &stationary_cv, &sun_cv};
    cfg.all_lights_off = true;
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require(baked_cv.value() == 1u && stationary_cv.value() == 0u && sun_cv.value() == 0u &&
                status().baked_lighting_disabled,
            "cvar resolver must disable baked lightmaps, stationary lights, and sunlight");

    cfg.all_lights_off = false;
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require(baked_cv.value() == 0u && stationary_cv.value() == 1u && sun_cv.value() == 1u &&
                !status().baked_lighting_disabled,
            "cvar resolver must restore all 3 lighting ConVars cleanly");

    // 3. Explicit unit-test slot overrides must still take precedence over cvar resolver.
    void* override_slot = &override_baked_cv;
    set_light_cvar_slots_for_test(&override_slot, nullptr, nullptr);
    cfg.all_lights_off = true;
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require(override_baked_cv.value() == 1u && baked_cv.value() == 0u &&
                status().baked_lighting_disabled,
            "gTest*Slot must take precedence over registered FindCvarDataFn resolver");

    // 4. Clearing resolver via reset_for_test restores values and drops callback.
    reset_for_test();
    require(override_baked_cv.value() == 0u && stationary_cv.value() == 1u && sun_cv.value() == 1u,
            "reset_for_test must restore ConVars and clear cvar resolver");
    gResolverFixture = {};
}

void test_rtti_vtable_resolution_on_synthetic_pe() {
    reset_for_test();

    // Construct a minimal in-memory PE64 image with .rdata (0x1000..0x3000) and
    // .data (0x3000..0x5000), placing all 10 scene object RTTI vtables at
    // non-default shifted RVAs.
    constexpr std::uint32_t kRdataVa = 0x1000;
    constexpr std::uint32_t kRdataSz = 0x2000;
    constexpr std::uint32_t kDataVa = 0x3000;
    constexpr std::uint32_t kDataSz = 0x2000;
    std::vector<unsigned char> pe(0x5000, 0);

    IMAGE_DOS_HEADER dos{};
    dos.e_magic = IMAGE_DOS_SIGNATURE;
    dos.e_lfanew = 0x40;
    std::memcpy(pe.data(), &dos, sizeof(dos));

    IMAGE_NT_HEADERS64 nt{};
    nt.Signature = IMAGE_NT_SIGNATURE;
    nt.FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt.FileHeader.NumberOfSections = 2;
    nt.FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    nt.OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt.OptionalHeader.SizeOfImage = std::uint32_t(pe.size());
    std::memcpy(pe.data() + 0x40, &nt, sizeof(nt));

    auto* secs = reinterpret_cast<IMAGE_SECTION_HEADER*>(
        pe.data() + 0x40 + 4 + sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader);
    std::memcpy(secs[0].Name, ".rdata", 6);
    secs[0].VirtualAddress = kRdataVa;
    secs[0].Misc.VirtualSize = kRdataSz;
    secs[0].SizeOfRawData = kRdataSz;
    std::memcpy(secs[1].Name, ".data", 5);
    secs[1].VirtualAddress = kDataVa;
    secs[1].Misc.VirtualSize = kDataSz;
    secs[1].SizeOfRawData = kDataSz;

    const auto pe_base = reinterpret_cast<std::uintptr_t>(pe.data());
    const char* mangled[10] = {
        ".?AVCAggregateSceneObject@@",
        ".?AVCSceneObject@@",
        ".?AVCSceneAnimatableObject@@",
        ".?AVCClutterSceneObject@@",
        ".?AVCInstancedMeshSceneObject@@",
        ".?AVCMeshBuilderSceneObject@@",
        ".?AVCSceneBarnLightObject@@",
        ".?AVCSceneLightProbeVolumeObject@@",
        ".?AVCSceneFarfieldProbeVolumeObject@@",
        ".?AVCSceneLightObject@@",
    };
    std::uintptr_t shifted_vt_rva[10]{};
    for (int i = 0; i < 10; ++i) {
        const std::uint32_t td_rva = kDataVa + 0x100u + std::uint32_t(i) * 0x80u;
        const std::uint32_t name_rva = td_rva + 0x10u;
        std::memcpy(pe.data() + name_rva, mangled[i], std::strlen(mangled[i]) + 1);

        const std::uint32_t col_rva = kRdataVa + 0x100u + std::uint32_t(i) * 0x40u;
        const std::uint32_t sig = 1u;
        const std::uint32_t zero = 0u;
        std::memcpy(pe.data() + col_rva + 0x0, &sig, 4);
        std::memcpy(pe.data() + col_rva + 0x4, &zero, 4);
        std::memcpy(pe.data() + col_rva + 0x8, &zero, 4);
        std::memcpy(pe.data() + col_rva + 0xC, &td_rva, 4);

        const std::uint32_t vt_meta_rva = kRdataVa + 0x800u + std::uint32_t(i) * 0x40u;
        const std::uint64_t col_va = static_cast<std::uint64_t>(pe_base + col_rva);
        std::memcpy(pe.data() + vt_meta_rva, &col_va, 8);
        shifted_vt_rva[i] = vt_meta_rva + 8u;
    }

    set_scene_module_base(pe_base);

    FakeSceneWorld world{};
    FakeSceneObject agg{}, prop{}, anim{}, clutter{}, inst{}, mesh{}, barn{}, lpv{}, farp{},
        slight{}, stale_prop{};
    const float pos[3]{240.0f, 0.0f, 40.0f};
    const float bmin[3]{220.0f, -20.0f, 0.0f};
    const float bmax[3]{260.0f, 20.0f, 80.0f};
    const float warm[3]{4000.0f, 3500.0f, 3000.0f};

    agg.init(pe_base + shifted_vt_rva[0], &world, pos, bmin, bmax);
    prop.init(pe_base + shifted_vt_rva[1], &world, pos, bmin, bmax);
    anim.init(pe_base + shifted_vt_rva[2], &world, pos, bmin, bmax, 0x00010020u);
    clutter.init(pe_base + shifted_vt_rva[3], &world, pos, bmin, bmax);
    inst.init(pe_base + shifted_vt_rva[4], &world, pos, bmin, bmax);
    mesh.init(pe_base + shifted_vt_rva[5], &world, pos, bmin, bmax);
    barn.init(pe_base + shifted_vt_rva[6], &world, pos, bmin, bmax);
    std::memcpy(barn.raw + kObjectBarnDesc + kBarnDescColor, warm, sizeof(warm));
    barn.raw[kObjectBarnDesc + kBarnDescFlags] = kBarnFlagLit;
    lpv.init(pe_base + shifted_vt_rva[7], &world, pos, bmin, bmax);
    farp.init(pe_base + shifted_vt_rva[8], &world, pos, bmin, bmax);
    slight.init(pe_base + shifted_vt_rva[9], &world, pos, bmin, bmax);
    std::memcpy(slight.raw + kObjectLightDesc + kLightDescColor, warm, sizeof(warm));
    // Object using stale hardcoded build-6965 RVA must be rejected on this PE.
    stale_prop.init(pe_base + kVtableSceneObject, &world, pos, bmin, bmax);

    FakeWorldEntry stat_entries[6]{};
    stat_entries[0].obj = &agg;
    stat_entries[1].obj = &prop;
    stat_entries[2].obj = &clutter;
    stat_entries[3].obj = &inst;
    stat_entries[4].obj = &mesh;
    stat_entries[5].obj = &stale_prop;
    world.set_list(kWorldStaticList, stat_entries, 6);

    FakeWorldEntry dyn_entries[5]{};
    dyn_entries[0].obj = &anim;
    dyn_entries[1].obj = &barn;
    dyn_entries[2].obj = &lpv;
    dyn_entries[3].obj = &farp;
    dyn_entries[4].obj = &slight;
    world.set_list(kWorldDynamicList, dyn_entries, 5);

    mw::Config empty_cfg{};
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    scan_scene_world(&world, 0u);

    const auto st = status();
    require(st.observed_pieces == 4,
            "RTTI scan on synthetic PE must accept 4 editable geometry vtables and reject Instanced/MeshBuilder/stale");
    require(st.observed_lamps == 2,
            "RTTI scan on synthetic PE must classify both BarnLight and CSceneLightObject");

    // Verify All lights off mutes both RTTI-resolved lamps and both RTTI-resolved probes.
    mw::Config mute_all{};
    mute_all.all_lights_off = true;
    sync_desired_with_generation(&mute_all, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require((barn.type_flags() & kObjectTypeDisabledBit) != 0 &&
                (slight.type_flags() & kObjectTypeDisabledBit) != 0 &&
                (lpv.type_flags() & kObjectTypeDisabledBit) != 0 &&
                (farp.type_flags() & kObjectTypeDisabledBit) != 0,
            "RTTI-resolved lamps and diffuse probes must mute under All lights off");

    // Restore, then verify non-PE synthetic base still falls back to kVtable* defaults cleanly.
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    reset_for_test();
    constexpr std::uintptr_t kFakeBase = 0x10000000ULL;
    set_scene_module_base(kFakeBase);
    FakeSceneObject fallback_prop{};
    fallback_prop.init(kFakeBase + kVtableSceneObject, &world, pos, bmin, bmax);
    FakeWorldEntry fb_entries[1]{};
    fb_entries[0].obj = &fallback_prop;
    world.set_list(kWorldStaticList, fb_entries, 1);
    world.set_list(kWorldDynamicList, nullptr, 0);
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    scan_scene_world(&world, 0u);
    require(status().observed_pieces == 1,
            "non-PE synthetic base must fall back to default kVtable* constants");
    reset_for_test();
}

struct FakeModelData {
    void* vtable = nullptr;
    const char* name = nullptr;
};
struct FakeResHandle {
    FakeModelData* data = nullptr;
};

void test_smoke_column_and_particle_fx_filtering() {
    reset_for_test();
    constexpr std::uintptr_t kBase = 0x7FF600000000ULL;
    set_scene_module_base(kBase);

    // Pure name classifier checks.
    require(is_excluded_fx_model_name("models/hideout/chimney_smoke_card_a.vmdl"),
            "chimney_smoke_card_a must be excluded");
    require(is_excluded_fx_model_name("models/hideout/fortune_teller_smoke.vmdl"),
            "fortune_teller_smoke must be excluded");
    require(is_excluded_fx_model_name("models/effects/fog_plane_01.vmdl"),
            "models/effects/fog_plane_01 must be excluded");
    require(is_excluded_fx_model_name("models/effects/steam_blob_01.vmdl"),
            "steam_blob_01 must be excluded");
    require(is_excluded_fx_model_name("models/clouds/blender/sky_funnelcloud_hideout_01.vmdl"),
            "sky_funnelcloud must be excluded");
    require(is_excluded_fx_model_name("models/particle/skull.vmdl"),
            "models/particle/ models must be excluded");
    require(!is_excluded_fx_model_name("models/props_city/fire_hydrant.vmdl"),
            "normal map prop fire_hydrant must remain editable");
    require(!is_excluded_fx_model_name("models/props_street/street_lamp_01.vmdl"),
            "normal map prop street_lamp_01 must remain editable");

    FakeSceneWorld world{};
    const float pos[3]{200.0f, 0.0f, 40.0f};
    const float bmin[3]{180.0f, -20.0f, 0.0f};
    const float bmax[3]{220.0f, 20.0f, 80.0f};

    FakeModelData smoke_md{nullptr, "models/hideout/chimney_smoke_card_a.vmdl"};
    FakeResHandle smoke_rh{&smoke_md};
    FakeModelData prop_md{nullptr, "models/props_city/fire_hydrant.vmdl"};
    FakeResHandle prop_rh{&prop_md};

    // Static list: real prop kept; smoke card, overlay decal, instanced mesh, mesh builder skipped.
    FakeSceneObject real_static{}, smoke_card{}, overlay_sheet{}, inst_particle{}, mb_fx{};
    real_static.init(kBase + kVtableSceneObject, &world, pos, bmin, bmax);
    *reinterpret_cast<void**>(real_static.raw + kObjectRenderableHandle) = &prop_rh;

    smoke_card.init(kBase + kVtableSceneObject, &world, pos, bmin, bmax);
    *reinterpret_cast<void**>(smoke_card.raw + kObjectRenderableHandle) = &smoke_rh;

    overlay_sheet.init(kBase + kVtableSceneObject, &world, pos, bmin, bmax);
    *reinterpret_cast<std::uint64_t*>(overlay_sheet.raw + kObjectTypeFlags) |= kObjectTypeOverlay;

    inst_particle.init(kBase + kVtableInstancedMeshObject, &world, pos, bmin, bmax);
    mb_fx.init(kBase + kVtableMeshBuilderObject, &world, pos, bmin, bmax);

    FakeWorldEntry stat[5]{};
    stat[0].obj = &real_static;
    stat[1].obj = &smoke_card;
    stat[2].obj = &overlay_sheet;
    stat[3].obj = &inst_particle;
    stat[4].obj = &mb_fx;
    world.set_list(kWorldStaticList, stat, 5);

    // Dynamic list: entity-owned real prop kept; ownerless particle C_OP_RenderModels smoke swarm
    // (40 boxes like findingmatch_old_woman_smoke.vpcf) and entity-owned smoke prop skipped!
    FakeSceneObject real_dyn{}, dyn_smoke_ent{}, particle_swarm[4]{};
    real_dyn.init(kBase + kVtableAnimatableObject, &world, pos, bmin, bmax, 0x00020045u);
    *reinterpret_cast<void**>(real_dyn.raw + kObjectRenderableHandle) = &prop_rh;

    dyn_smoke_ent.init(kBase + kVtableAnimatableObject, &world, pos, bmin, bmax, 0x00020046u);
    *reinterpret_cast<void**>(dyn_smoke_ent.raw + kObjectRenderableHandle) = &smoke_rh;

    FakeWorldEntry dyn[6]{};
    dyn[0].obj = &real_dyn;
    dyn[1].obj = &dyn_smoke_ent;
    for (int i = 0; i < 4; ++i) {
        particle_swarm[i].init(kBase + kVtableAnimatableObject, &world, pos, bmin, bmax, kNoOwner);
        dyn[2 + i].obj = &particle_swarm[i];
    }
    world.set_list(kWorldDynamicList, dyn, 6);

    mw::Config empty_cfg{};
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    scan_scene_world(&world, 0u);

    require(status().observed_pieces == 2,
            "smoke columns, particle swarms, overlays, and mesh-builder FX must all be excluded, "
            "leaving only the 2 real map props");
    reset_for_test();
}

void test_emissive_window_and_lamp_bulb_all_lights_off() {
    reset_for_test();
    constexpr std::uintptr_t kBase = 0x7FF600000000ULL;
    set_scene_module_base(kBase);

    // Real Midtown & Hideout emissive meshes must match.
    require(is_emissive_window_model_name(
                "maps/dl_midtown/worldnodes/n0_lr0_agg_merge_street_lamp_illum_01_0.vmdl"),
            "street_lamp_illum must match emissive mute");
    require(is_emissive_window_model_name(
                "maps/dl_midtown/worldnodes/n0_lr0_agg_merge_window_factory_01_illum_0.vmdl"),
            "window_factory_01_illum must match emissive mute");
    require(is_emissive_window_model_name(
                "maps/dl_midtown/worldnodes/n0_lr0_agg_merge_chinatown_sign_emissive_01_0.vmdl"),
            "chinatown_sign_emissive must match emissive mute");
    require(is_emissive_window_model_name(
                "maps/dl_midtown/worldnodes/n0_lr0_agg_merge_backdrop_sign_lit_01_0.vmdl"),
            "backdrop_sign_lit must match emissive mute");
    require(is_emissive_window_model_name(
                "maps/dl_midtown/worldnodes/n0_lr0_agg_merge_prop_billboard_lamp_bulb_01_0.vmdl"),
            "prop_billboard_lamp_bulb must match emissive mute");
    require(is_emissive_window_model_name("models/hideout/hideout_sandbox_neonsign.vmdl"),
            "hideout_sandbox_neonsign must match emissive mute");
    require(is_emissive_window_model_name("models/city/building_windows_01_on.vmdl"),
            "building_windows_01_on must match emissive mute");

    // Non-emissive geometry, unlit glass, satellites, cars, frames, poles, and metal fixtures must NOT match.
    require(!is_emissive_window_model_name(
                "maps/dl_midtown/worldnodes/n0_lr0_agg_merge_glass_shop_01_unlit_0.vmdl"),
            "unlit glass must never match emissive mute");
    require(!is_emissive_window_model_name(
                "maps/dl_midtown/worldnodes/n0_lr0_agg_merge_satellite_dishes_0.vmdl"),
            "satellite_dishes must never match emissive mute");
    require(!is_emissive_window_model_name("models/hideout/hideout_window_frame02.vmdl"),
            "window frame must never match emissive mute");
    require(!is_emissive_window_model_name("models/props_lamps/wall_lamp_02.vmdl"),
            "physical lamp fixture wall_lamp_02 must never match emissive mute");
    require(!is_emissive_window_model_name("models/props_city/taxi_cab_01.vmdl"),
            "cars/taxis must never match emissive mute");
    require(!is_emissive_window_model_name("models/props_street/streetlamp_pole_metal.vmdl"),
            "metal lamp poles must never match emissive mute");

    FakeSceneWorld world{};
    const float pos[3]{200.0f, 0.0f, 40.0f};
    const float bmin[3]{180.0f, -20.0f, 0.0f};
    const float bmax[3]{220.0f, 20.0f, 80.0f};

    FakeModelData win_md{
        nullptr, "maps/dl_midtown/worldnodes/n0_lr0_agg_merge_street_lamp_illum_01_0.vmdl"};
    FakeResHandle win_rh{&win_md};
    FakeModelData car_md{nullptr, "models/props_city/taxi_cab_01.vmdl"};
    FakeResHandle car_rh{&car_md};

    FakeSceneObject lit_win{}, taxi{};
    lit_win.init(kBase + kVtableAggregateObject, &world, pos, bmin, bmax);
    *reinterpret_cast<void**>(lit_win.raw + kObjectRenderableHandle) = &win_rh;
    taxi.init(kBase + kVtableSceneObject, &world, pos, bmin, bmax);
    *reinterpret_cast<void**>(taxi.raw + kObjectRenderableHandle) = &car_rh;

    FakeWorldEntry stat[2]{};
    stat[0].obj = &lit_win;
    stat[1].obj = &taxi;
    world.set_list(kWorldStaticList, stat, 2);

    mw::Config cfg{};
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    scan_scene_world(&world, 0u);

    cfg.all_lights_off = true;
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require((lit_win.type_flags() & kObjectTypeDisabledBit) != 0,
            "All lights off must mute emissive streetlamp/window mesh");
    require((taxi.type_flags() & kObjectTypeDisabledBit) == 0,
            "All lights off must leave cars and physical props visible");

    cfg.all_lights_off = false;
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    require((lit_win.type_flags() & kObjectTypeDisabledBit) == 0,
            "Turning All lights off back off must restore emissive meshes cleanly");
    reset_for_test();
}

} // namespace

int main() {
    try {
        test_world_scan_vtable_filter_and_picking();
        test_all_lights_off_preserves_probes_envmaps_and_dolly_lights();
        test_depth_occluded_camera_collision_picking();
        test_individual_pieces_visible_bounds_and_skinned_bones();
        test_cvar_resolver_callback_and_fail_closed();
        test_rtti_vtable_resolution_on_synthetic_pe();
        test_smoke_column_and_particle_fx_filtering();
        test_emissive_window_and_lamp_bulb_all_lights_off();
        std::puts("map_edit_runtime_tests: OK");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "map_edit_runtime_tests FAILED: %s\n", e.what());
        return 1;
    }
}
