// Hermetic unit tests for Interactive Map Pieces & Click-to-Mute Map Lamps runtime
// (dolly_map_edit_runtime_win.cpp): build-6965 vtable filtering, CSceneWorld static
// and dynamic table scanning, 6-frustum BarnLight grouping/muting/drift-reenforce,
// CSceneLightObject muting, stale-frame scan alignment, and prop-over-architecture picking.

#include "dolly_map_edit_runtime.hpp"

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

    std::uint64_t object_flags() const {
        return *reinterpret_cast<const std::uint64_t*>(raw + kObjectFlags);
    }
    std::uint64_t type_flags() const {
        return *reinterpret_cast<const std::uint64_t*>(raw + kObjectTypeFlags);
    }
    std::uint8_t render_byte() const { return raw[kObjectRenderByte]; }
};

struct alignas(16) FakeWorldEntry {
    unsigned char pad[0x28]{};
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

    // 1. Static prop inside a large enclosing architecture chunk.
    FakeSceneObject prop{};
    const float prop_pos[3]{200.0f, 0.0f, 40.0f};
    const float prop_min[3]{180.0f, -20.0f, 0.0f};
    const float prop_max[3]{220.0f, 20.0f, 80.0f};
    prop.init(kBase + kVtableSceneObject, &world, prop_pos, prop_min, prop_max);

    FakeSceneObject arch{};
    const float arch_pos[3]{0.0f, 0.0f, 0.0f};
    const float arch_min[3]{100.0f, -1200.0f, -100.0f};
    const float arch_max[3]{6000.0f, 1200.0f, 1400.0f};
    arch.init(kBase + kVtableAggregateObject, &world, arch_pos, arch_min, arch_max);

    // 2. Invisible proxy / volume / decal / envmap objects that MUST be rejected.
    FakeSceneObject rt_proxy{}, ao_proxy{}, sdf_proxy{}, decal_proxy{}, envmap_proxy{},
        disabled_prop{};
    const float pmin[3]{185.0f, -15.0f, 10.0f};
    const float pmax[3]{215.0f, 15.0f, 70.0f};
    rt_proxy.init(kBase + 0x612158ULL, &world, prop_pos, pmin, pmax);
    ao_proxy.init(kBase + 0x6125F0ULL, &world, prop_pos, pmin, pmax);
    sdf_proxy.init(kBase + 0x614BE8ULL, &world, prop_pos, pmin, pmax);
    decal_proxy.init(kBase + 0x614150ULL, &world, prop_pos, pmin, pmax);
    envmap_proxy.init(kBase + 0x61AFA0ULL, &world, prop_pos, pmin, pmax);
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

    FakeWorldEntry static_entries[8]{};
    static_entries[0].obj = &prop;
    static_entries[1].obj = &arch;
    static_entries[2].obj = &rt_proxy;
    static_entries[3].obj = &ao_proxy;
    static_entries[4].obj = &sdf_proxy;
    static_entries[5].obj = &decal_proxy;
    static_entries[6].obj = &envmap_proxy;
    static_entries[7].obj = &disabled_prop;
    world.set_list(kWorldStaticList, static_entries, 8);

    FakeWorldEntry dynamic_entries[8]{};
    for (int f = 0; f < 6; ++f)
        dynamic_entries[f].obj = &barn_faces[f];
    dynamic_entries[6].obj = &dark_barn;
    dynamic_entries[7].obj = &scene_light;
    world.set_list(kWorldDynamicList, dynamic_entries, 8);

    // Advance gLatestFrame via observe_scene_object as live producer hooks do, then run
    // scan_scene_world(world, 0) to confirm static props are never flagged stale.
    observe_scene_object(&prop, kNoOwner, 50000u);
    mw::Config empty_cfg{};
    sync_desired_with_generation(&empty_cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    scan_scene_world(&world, 0u);

    const auto st = status();
    require(st.observed_pieces == 2,
            "vtable allowlist + baseline-hidden filter must accept exactly prop + arch");
    require(st.observed_lamps == 2,
            "6-frustum BarnLight must group into 1 lamp + 1 CSceneLightObject (zero-color skipped)");

    // Picking through both prop and enclosing arch must pick prop first.
    const float ray_origin[3]{0.0f, 0.0f, 40.0f};
    const float ray_to_prop[3]{1.0f, 0.0f, 0.0f};
    const float depth_prop[3]{180.0f, 0.0f, 40.0f};
    PickedCandidate cand{};
    require(pick_piece_ray(ray_origin, ray_to_prop, true, depth_prop, cand),
            "pick_piece_ray should hit static prop after high-frame observe + world scan");
    require(cand.scene_object == &prop && cand.piece_class == kPieceStaticProp,
            "individual prop must beat enclosing architecture chunk");

    // Picking open architecture away from prop must hit the large architecture chunk directly.
    const float ray_to_arch[3]{1.0f, 0.6f, 0.2f};
    const float depth_arch[3]{800.0f, 480.0f, 200.0f};
    PickedCandidate arch_cand{};
    require(pick_piece_ray(ray_origin, ray_to_arch, true, depth_arch, arch_cand),
            "large architecture chunk up to 12000 HU must remain directly pickable");
    require(arch_cand.scene_object == &arch && arch_cand.piece_class == kPieceArchitecture,
            "open architecture hit must classify as kPieceArchitecture");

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
        snapshot_visible_lamps(cam_pos, cam_ang, 90.0f, 1920.0f, 1080.0f, 4096.0f, visible, 8);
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

    // Every one of the 6 BarnLight frusta must be disabled, zero-color, and cleared of kBarnFlagLit.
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

    // CSceneLightObject must also zero color, cast_shadows, contrib, and set bit 60.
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

    // Rescanning world while muted must keep both lamps visible with muted=true.
    scan_scene_world(&world, 0u);
    const std::size_t vn_muted =
        snapshot_visible_lamps(cam_pos, cam_ang, 90.0f, 1920.0f, 1080.0f, 4096.0f, visible, 8);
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

void test_all_lights_off_bulk_mute_and_restore() {
    reset_for_test();
    constexpr std::uintptr_t kBase = 0x7FF600000000ULL;
    set_scene_module_base(kBase);

    FakeSceneWorld world{};
    FakeSceneObject map_barn[6]{};
    FakeSceneObject map_scene_light{};
    FakeSceneObject dolly_own_barn{};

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

    void* excluded[1]{&dolly_own_barn};
    set_dolly_owned_objects(excluded, 1);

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
    scan_scene_world(&world, 0u);
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);

    // All 6 map BarnLight frusta + map CSceneLightObject are muted; Dolly's own light is untouched!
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
    {
        float c[3]{};
        std::memcpy(c, dolly_own_barn.raw + kObjectBarnDesc + kBarnDescColor, sizeof(c));
        require((dolly_own_barn.type_flags() & kObjectTypeDisabledBit) == 0 &&
                    std::fabs(c[0] - col_dolly[0]) < 1e-3f &&
                    dolly_own_barn.raw[kObjectBarnDesc + kBarnDescFlags] == kBarnFlagLit,
                "All lights off must NEVER mute Dolly-owned Stage lights");
    }

    // Drift on face 2 while All lights off is ON gets re-muted automatically.
    std::memcpy(map_barn[2].raw + kObjectBarnDesc + kBarnDescColor, col_a, sizeof(col_a));
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
    {
        float c[3]{1.0f, 1.0f, 1.0f};
        std::memcpy(c, map_barn[2].raw + kObjectBarnDesc + kBarnDescColor, sizeof(c));
        require(c[0] == 0.0f, "All lights off must re-enforce drift on bulk-muted frusta");
    }

    // Toggle All lights off back OFF -> every map light restores exact original state.
    cfg.all_lights_off = false;
    sync_desired_with_generation(&cfg, &world, 1u, nullptr, fake_sync_flags, fake_set_bounds,
                                 nullptr, fake_light_bounds);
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
    reset_for_test();
}

} // namespace

int main() {
    try {
        test_world_scan_vtable_filter_and_picking();
        test_all_lights_off_bulk_mute_and_restore();
        std::puts("map_edit_runtime_tests: OK");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "map_edit_runtime_tests FAILED: %s\n", e.what());
        return 1;
    }
}
