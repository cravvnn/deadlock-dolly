// Stage FX size specs: hand-built particle definitions (a numeric radius CP,
// a beam end CP, an implicit CP writer, a child that uses the CP as a place,
// a duration component, a missing child) and, with the game installed, the
// stock effects the Size slider was checked against in pak01_dir.vpk.
//
// `stage_fx_meta_tests --sweep` prints the spec of every stock effect.
#include "dolly_source2_kv3.hpp"
#include "dolly_stage_fx_meta.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using dolly::source2::Kv3;
using namespace dolly::stage_fx;

namespace {

int gChecks = 0;

void require(bool value, const std::string& message) {
    ++gChecks;
    if (!value)
        throw std::runtime_error(message);
}

Kv3 str(const char* text) {
    Kv3 v;
    v.type = Kv3::Type::String;
    v.s = text;
    return v;
}
Kv3 num(std::int64_t value) {
    Kv3 v;
    v.type = Kv3::Type::Int;
    v.i = value;
    return v;
}
Kv3 real(double value) {
    Kv3 v;
    v.type = Kv3::Type::Double;
    v.d = value;
    return v;
}
Kv3 boolean(bool value) {
    Kv3 v;
    v.type = Kv3::Type::Bool;
    v.b = value;
    return v;
}
Kv3 arr(std::vector<Kv3> items) {
    Kv3 v;
    v.type = Kv3::Type::Array;
    v.arr = std::move(items);
    return v;
}
Kv3 obj(std::vector<std::pair<std::string, Kv3>> members) {
    Kv3 v;
    v.type = Kv3::Type::Object;
    v.obj = std::move(members);
    return v;
}
Kv3 vec(double x, double y, double z) { return arr({real(x), real(y), real(z)}); }

// The authored preview drivers: CP0 at the origin plus (cp, value).
Kv3 preview(int cp, Kv3 value, const char* attach = "PATTACH_WORLDORIGIN") {
    return arr({obj({{"m_name", str("preview")},
                     {"m_drivers", arr({obj({{"m_entityName", str("self")}}),
                                        obj({{"m_iControlPoint", num(cp)},
                                             {"m_iAttachType", str(attach)},
                                             {"m_vecOffset", std::move(value)},
                                             {"m_entityName", str("self")}})})}})});
}
// A float input reading component `component` of control point `cp`.
Kv3 cp_input(int cp, int component) {
    return obj({{"m_nType", str("PF_TYPE_CONTROL_POINT_COMPONENT")},
                {"m_nControlPoint", num(cp)},
                {"m_nVectorComponent", num(component)},
                {"m_nScalarAttribute", num(3)}});
}
Kv3 definition(Kv3 configs, std::vector<Kv3> initializers, std::vector<Kv3> operators = {},
               std::vector<const char*> children = {}) {
    std::vector<Kv3> refs;
    for (const char* child : children)
        refs.push_back(obj({{"m_ChildRef", str(child)}}));
    return obj({{"_class", str("CParticleSystemDefinition")},
                {"m_controlPointConfigurations", std::move(configs)},
                {"m_Initializers", arr(std::move(initializers))},
                {"m_Operators", arr(std::move(operators))},
                {"m_Children", arr(std::move(refs))}});
}
Kv3 sphere_radius(int cp, int component) {
    return obj({{"_class", str("C_INIT_CreateWithinSphereTransform")},
                {"m_fRadiusMax", cp_input(cp, component)}});
}

SizeSpec spec_of(const Kv3& root, const std::map<std::string, Kv3>& children = {},
                 std::string* why = nullptr) {
    const ParticleTree child = [&](const std::string& path) -> const Kv3* {
        const auto it = children.find(path);
        return it == children.end() ? nullptr : &it->second;
    };
    return size_spec_from_tree(root, child, why);
}

void test_trees() {
    // A ring: CP1 = (radius 350, duration 5, 1); X sizes a sphere, Y stops it.
    const Kv3 ring = definition(
        preview(1, vec(350, 5, 1)), {sphere_radius(1, 0)},
        {obj({{"_class", str("C_OP_StopAfterCPDuration")}, {"m_flDuration", cp_input(1, 1)}})});
    SizeSpec spec = spec_of(ring);
    require(spec.resizable && spec.cp_index == 1 && spec.scale_axes == 0x1 &&
                spec.base_value[0] == 350.0f && spec.base_value[1] == 5.0f &&
                spec.base_value[2] == 1.0f,
            "a radius CP is resizable on X only");

    // InitFloat writes the radius by default; with output field 1 (lifetime) not.
    const Kv3 init_radius =
        definition(preview(1, vec(40, 0, 0)),
                   {obj({{"_class", str("C_INIT_InitFloat")}, {"m_InputValue", cp_input(1, 0)}})});
    require(spec_of(init_radius).resizable, "InitFloat writes the radius when no field is named");
    const Kv3 init_life = definition(preview(1, vec(40, 0, 0)),
                                     {obj({{"_class", str("C_INIT_InitFloat")},
                                           {"m_InputValue", cp_input(1, 0)},
                                           {"m_nOutputField", num(1)}})});
    require(!spec_of(init_life).resizable, "a lifetime CP is not a size");

    // A component read both as a size and as something else stays fixed.
    const Kv3 mixed = definition(
        preview(1, vec(100, 0, 0)), {sphere_radius(1, 0)},
        {obj({{"_class", str("C_OP_StopAfterCPDuration")}, {"m_flDuration", cp_input(1, 0)}})});
    require(!spec_of(mixed).resizable, "a component with a non-size read is not scaled");

    // A beam: CP1 is the far end (a control point number on an operator).
    const Kv3 beam = definition(
        preview(1, vec(0, 200, 0)), {sphere_radius(1, 0)},
        {obj({{"_class", str("C_OP_DistanceToTransform")},
              {"m_TransformStart", obj({{"m_nControlPoint", num(1)}})}})});
    std::string why;
    require(!spec_of(beam, {}, &why).resizable && why.find("CP1 is a place") != std::string::npos,
            "a CP used as a place is never a size");

    // A vector input reading CP1 as a relative position.
    const Kv3 relative = definition(
        preview(1, vec(64, 0, 0)), {sphere_radius(1, 0)},
        {obj({{"_class", str("C_OP_SetVec")},
              {"m_InputValue", obj({{"m_nType", str("PVEC_TYPE_CP_RELATIVE_POSITION")},
                                    {"m_nControlPoint", num(1)}})}})});
    require(!spec_of(relative).resizable, "a relative position input is a place");

    // An operator whose omitted member defaults to CP1 writes CP1.
    const Kv3 implicit =
        definition(preview(1, vec(64, 0, 0)), {sphere_radius(1, 0)},
                   {obj({{"_class", str("C_OP_SetSingleControlPointPosition")},
                         {"m_vecCP1Pos", vec(0, 0, 100)}})});
    require(!spec_of(implicit).resizable, "an implicit CP1 writer makes CP1 a place");
    const Kv3 explicit_writer =
        definition(preview(1, vec(64, 0, 0)), {sphere_radius(1, 0)},
                   {obj({{"_class", str("C_OP_SetSingleControlPointPosition")},
                         {"m_nCP1", num(5)}})});
    require(spec_of(explicit_writer).resizable, "a writer of another CP leaves CP1 a size");

    // Uses in a child count; a child that cannot be read keeps the effect fixed.
    const Kv3 parent = definition(preview(2, vec(200, 0, 0)), {}, {},
                                  {"particles/test/child_radius.vpcf"});
    std::map<std::string, Kv3> children;
    children["particles/test/child_radius.vpcf"] = definition(arr({}), {sphere_radius(2, 0)});
    spec = spec_of(parent, children);
    require(spec.resizable && spec.cp_index == 2 && spec.base_value[0] == 200.0f,
            "a child's radius read sizes the parent's CP2");
    children["particles/test/child_radius.vpcf"] = definition(
        arr({}), {sphere_radius(2, 0)},
        {obj({{"_class", str("C_OP_MovementPlaceOnGround")}, {"m_nRefCP1", num(2)}})});
    require(!spec_of(parent, children).resizable, "a child's place use wins");
    require(!spec_of(parent).resizable, "a missing child keeps the effect fixed");

    // No authored value, a hitbox attach, CP0 and a zero base are fixed.
    require(!spec_of(definition(arr({}), {sphere_radius(1, 0)})).resizable,
            "no preview configuration");
    require(!spec_of(definition(preview(1, vec(64, 0, 0), "PATTACH_POINT_FOLLOW"),
                                {sphere_radius(1, 0)}))
                 .resizable,
            "a CP attached to the model is a place");
    require(!spec_of(definition(preview(1, vec(0, 0, 0)), {sphere_radius(1, 0)})).resizable,
            "a zero authored radius has nothing to scale");
    require(!spec_of(definition(preview(1, vec(64, 0, 0)), {sphere_radius(0, 0)})).resizable,
            "CP0 is never a size");
    // A CP-named int on the definition itself (a cull point) is a place.
    Kv3 culled = ring;
    culled.obj.push_back({"m_nCullControlPoint", num(1)});
    require(!spec_of(culled).resizable, "a definition-level CP member is a place");
    // "CPU" members are not control points.
    Kv3 cpu = ring;
    cpu.obj.push_back({"m_nMinCPULevel", num(1)});
    require(spec_of(cpu).resizable, "a CPU level is not a control point");
    // Explicit *ControlPointNumber* / *CPNumber* fields are positional CPs,
    // while count keys (*NumControlPoints*, *CPCount*) are not.
    const Kv3 pos_lock = definition(
        preview(1, vec(64, 0, 0)), {sphere_radius(1, 0)},
        {obj({{"_class", str("C_OP_PositionLock")}, {"m_nControlPointNumber", num(1)}})});
    require(!spec_of(pos_lock).resizable, "m_nControlPointNumber marks CP1 as a place");
    const Kv3 path_end = definition(
        preview(1, vec(64, 0, 0)), {sphere_radius(1, 0)},
        {obj({{"_class", str("C_OP_MaintainSequentialPath")},
              {"m_PathParams", obj({{"m_nEndControlPointNumber", num(1)}})}})});
    require(!spec_of(path_end).resizable, "m_nEndControlPointNumber marks CP1 as a place");
    const Kv3 remap_out = definition(
        preview(1, vec(64, 0, 0)), {sphere_radius(1, 0)},
        {obj({{"_class", str("C_OP_RemapSpeedtoCP")}, {"m_nOutControlPointNumber", num(1)}})});
    require(!spec_of(remap_out).resizable, "m_nOutControlPointNumber marks CP1 as a place");
    const Kv3 cp_num = definition(
        preview(1, vec(64, 0, 0)), {sphere_radius(1, 0)},
        {obj({{"_class", str("C_OP_AttractToControlPoint")}, {"m_nCPNumber", num(1)}})});
    require(!spec_of(cp_num).resizable, "m_nCPNumber marks CP1 as a place");
    const Kv3 num_cps = definition(
        preview(1, vec(64, 0, 0)), {sphere_radius(1, 0)},
        {obj({{"_class", str("C_OP_Dummy")}, {"m_nNumControlPoints", num(1)}, {"m_nCPCount", num(1)}})});
    require(spec_of(num_cps).resizable, "count keys do not mark CP1 as a place");
    // Snapshot float inputs read a control point and mark it positional.
    const Kv3 snapshot = definition(
        preview(1, vec(64, 0, 0)), {sphere_radius(1, 0)},
        {obj({{"_class", str("C_OP_SetFloat")},
              {"m_InputValue", obj({{"m_nType", str("PF_TYPE_SNAPSHOT_CHANGED")},
                                    {"m_nControlPoint", num(1)}})}})});
    require(!spec_of(snapshot).resizable, "PF_TYPE_SNAPSHOT_CHANGED marks CP1 as a place");
    // A non-integer m_nOutputField fails closed rather than defaulting to radius.
    const Kv3 bad_output = definition(
        preview(1, vec(64, 0, 0)),
        {obj({{"_class", str("C_INIT_InitFloat")},
              {"m_nOutputField", str("3")},
              {"m_InputValue", cp_input(1, 0)}})});
    require(!spec_of(bad_output).resizable, "non-integer m_nOutputField fails closed");
    // Disabled and endcap children are skipped (endcaps only fire at teardown
    // and can carry unrelated CP1 references, as on dynamo_singularity).
    const Kv3 disabled_parent = obj(
        {{"_class", str("CParticleSystemDefinition")},
         {"m_controlPointConfigurations", preview(1, vec(64, 0, 0))},
         {"m_Initializers", arr({sphere_radius(1, 0)})},
         {"m_Children", arr({obj({{"m_ChildRef", str("particles/test/missing.vpcf")},
                                  {"m_bDisableChild", boolean(true)}}),
                             obj({{"m_ChildRef", str("particles/test/missing_endcap.vpcf")},
                                  {"m_bEndCap", boolean(true)}})})}});
    require(spec_of(disabled_parent).resizable, "disabled and endcap children are skipped");
}

// ----- installed game ----------------------------------------------------------------------

std::filesystem::path pak_path() {
#ifdef _WIN32
    wchar_t* env = nullptr;
    std::size_t length = 0;
    if (_wdupenv_s(&env, &length, L"DOLLY_DEADLOCK_PAK") == 0 && env) {
        std::filesystem::path path(env);
        free(env);
        return path;
    }
#else
    if (const char* env = std::getenv("DOLLY_DEADLOCK_PAK"))
        return env;
#endif
    return R"(B:\SteamLibrary\steamapps\common\Deadlock\game\citadel\pak01_dir.vpk)";
}

struct Expected {
    const char* path;
    bool resizable;
    int cp;
    float base[3];
    std::uint32_t axes;
};

int test_installed(bool sweep) {
    const auto pak = pak_path();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(pak, ec)) {
        std::printf("Deadlock pak01_dir.vpk not present; skipping installed effect checks.\n");
        return 0;
    }
    const dolly::source2::VpkReader vpk(pak, {"vpcf_c"});
    const ParticleReader read = [&vpk](const std::string& path, std::vector<std::uint8_t>& out) {
        return vpk.read(path, out);
    };
    const auto load = [&](const std::string& path, SizeSpec& spec, std::string& why) {
        std::vector<std::uint8_t> bytes;
        require(vpk.read(path, bytes), "missing " + path);
        return load_size_spec(bytes.data(), bytes.size(), read, spec, &why);
    };
    if (sweep) {
        std::size_t total = 0, sized = 0, failed = 0;
        std::vector<std::string> paths;
        vpk.for_each([&](const std::string& path, const auto&) { paths.push_back(path); });
        for (const std::string& path : paths) {
            SizeSpec spec;
            std::string why;
            const bool ok = load(path, spec, why);
            ++total;
            failed += ok ? 0u : 1u;
            sized += spec.resizable ? 1u : 0u;
            std::printf("%s %s", spec.resizable ? "resizable" : "fixed", path.c_str());
            if (spec.resizable)
                std::printf(" cp=%d base=(%g, %g, %g) axes=0x%x", spec.cp_index,
                            spec.base_value[0], spec.base_value[1], spec.base_value[2],
                            spec.scale_axes);
            std::printf("  [%s]\n", why.c_str());
        }
        std::printf("%zu of %zu effects resizable, %zu unreadable\n", sized, total, failed);
        return failed ? 1 : 0;
    }
    static const Expected kExpected[] = {
        // CP1 = (radius 350, duration 5, 1): X only, so the duration and Z stay.
        {"particles/abilities/dynamo/dynamo_singularity.vpcf_c", true, 1, {350, 5, 1}, 0x1},
        {"particles/abilities/bebop/bebop_sticky_bomb_explode.vpcf_c", true, 1, {350, 0, 0}, 0x1},
        {"particles/abilities/vampirebat/vampirebat_batcloud_bats.vpcf_c", true, 2, {200, 0, 0},
         0x1},
        {"particles/abilities/haze/haze_invis_smoke_bomb.vpcf_c", false, 0, {}, 0},
        {"particles/abilities/lash/lash_death_slam_start.vpcf_c", false, 0, {}, 0},
        {"particles/environment/creep_campfire.vpcf_c", false, 0, {}, 0},
        {"particles/abilities/familiar/familiar_ambient_candle.vpcf_c", false, 0, {}, 0},
        // CP2 also feeds a non-size attribute and CP3 is the target: fixed.
        {"particles/abilities/gigawatt/gigawatt_lightning_ball.vpcf_c", false, 0, {}, 0},
        // Beams and tethers: CP1 is the far end, a world position.
        {"particles/abilities/bebop/bebop_laser_beam.vpcf_c", false, 0, {}, 0},
        {"particles/abilities/ghost/ghost_life_drain_lv_beam.vpcf_c", false, 0, {}, 0},
        {"particles/abilities/area_leash_tether.vpcf_c", false, 0, {}, 0},
    };
    for (const Expected& expected : kExpected) {
        SizeSpec spec;
        std::string why;
        require(load(expected.path, spec, why), std::string("read ") + expected.path);
        require(spec.resizable == expected.resizable,
                std::string(expected.path) + (expected.resizable ? " resizable" : " fixed") +
                    " [" + why + "]");
        if (!expected.resizable)
            continue;
        require(spec.cp_index == expected.cp && spec.scale_axes == expected.axes &&
                    spec.base_value[0] == expected.base[0] &&
                    spec.base_value[1] == expected.base[1] &&
                    spec.base_value[2] == expected.base[2],
                std::string(expected.path) + " spec");
    }
    std::printf("installed effects checked (%zu)\n", std::size(kExpected));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::strcmp(argv[1], "--sweep") == 0)
            return test_installed(true);
        test_trees();
        test_installed(false);
    } catch (const std::exception& e) {
        std::cerr << "stage_fx_meta_tests FAILED: " << e.what() << "\n";
        return 1;
    }
    std::printf("stage_fx_meta_tests passed (%d checks)\n", gChecks);
    return 0;
}
