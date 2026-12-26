// Scene sandbox core: wire layout, decode, model path, transform/light math and
// the reconciler. Engine-free: no game module, hook or shared memory is used.
#include "dolly_scene_sandbox.hpp"
#include "dolly_source_axes.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include "scene_sandbox_barn_reference.inc"
using namespace dolly;
using namespace dolly::scene_sandbox;

void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
void close_to(double actual, double expected, const char* message, double tolerance = 1e-5) {
    require(std::isfinite(actual) && std::abs(actual - expected) <= tolerance, message);
}

SceneSandboxWireRow light_row(std::uint32_t uid, std::uint32_t light_type,
                              std::uint32_t library_index = 10) {
    SceneSandboxWireRow row{};
    row.uid = uid;
    row.flags = kRowVisible | kRowShadows | kRowLight;
    row.library_index = library_index;
    row.light_type = light_type;
    row.position[0] = 10;
    row.position[1] = 20;
    row.position[2] = 30;
    row.scale = 1;
    row.color[0] = 1;
    row.color[1] = 0.5f;
    row.color[2] = 0.25f;
    row.intensity = 2;
    row.radius = 640;
    row.inner_cone = 20;
    row.outer_cone = 50;
    std::snprintf(row.name, sizeof(row.name), "lamp %u", uid);
    return row;
}
SceneSandboxWireRow prop_row(std::uint32_t uid, const char* model) {
    SceneSandboxWireRow row{};
    row.uid = uid;
    row.flags = kRowVisible | kRowShadows;
    row.library_index = kStockPropIndex;
    row.position[0] = 1;
    row.position[1] = 2;
    row.position[2] = 3;
    row.angles[1] = 90;
    row.scale = 1.5f;
    row.intensity = 3;
    row.radius = 640;
    row.inner_cone = 22;
    row.outer_cone = 42;
    std::snprintf(row.model, sizeof(row.model), "%s", model);
    std::snprintf(row.name, sizeof(row.name), "prop %u", uid);
    return row;
}
SceneSandboxWireBlock block_with(const SceneSandboxWireRow* rows, std::uint32_t count,
                                 std::uint32_t sequence = 2) {
    SceneSandboxWireBlock block{};
    std::memcpy(block.header.magic, kMagic, sizeof(kMagic));
    block.header.sequence = sequence;
    block.header.abi = kAbi;
    block.header.capacity = kMaxItems;
    block.header.count = count;
    block.header.selected = count ? 0 : kAllSelected;
    std::snprintf(block.header.cache_dir, sizeof(block.header.cache_dir),
                  "C:\\Users\\Test\\cache\\scene_sandbox");
    for (std::uint32_t index = 0; index < count; ++index)
        block.rows[index] = rows[index];
    return block;
}
Item decoded_item(const SceneSandboxWireRow& row) {
    Item item{};
    const char* error = "";
    require(decode_row(row, item, &error), error);
    return item;
}

void test_wire_layout() {
    require(sizeof(SceneSandboxWireHeader) == 296, "header is 296 bytes");
    require(sizeof(SceneSandboxWireRow) == 396, "row is 396 bytes");
    require(sizeof(SceneSandboxWireBlock) == 25640, "block is 25640 bytes");
    require(offsetof(SceneSandboxWireRow, softness) == 392, "softness at 392");
    require(kAbi == 2, "DLYSCN01 ABI 2 carries softness");
    require(offsetof(SceneSandboxWireHeader, sequence) == 8, "sequence at 8");
    require(offsetof(SceneSandboxWireHeader, cache_dir) == 36, "cache dir at 36");
    require(offsetof(SceneSandboxWireRow, position) == 16, "position at 16");
    require(offsetof(SceneSandboxWireRow, scale) == 40, "scale at 40");
    require(offsetof(SceneSandboxWireRow, model) == 72, "model at 72");
    require(offsetof(SceneSandboxWireRow, name) == 328, "name at 328");
    require(kBlockBytes <= 32768, "block fits its 32 KiB page");
    static_assert(offsetof(SceneSandboxTransform, matrix) == 32, "CTransform prefix");
}

void test_decode() {
    const SceneSandboxWireRow rows[2] = {light_row(7, kWireSpot), prop_row(9, "models/props_street/crate.vmdl_c")};
    const auto block = block_with(rows, 2, 42);
    Config config{};
    require(decode(block, config), "valid block decodes");
    require(config.sequence == 42 && config.count == 2 && config.rejected == 0,
            "header fields");
    require(config.items[0].uid == 7 && config.items[0].is_light, "light row");
    require(config.items[1].uid == 9 && !config.items[1].is_light, "prop row");
    require(std::strcmp(config.items[1].model, "models/props_street/crate.vmdl") == 0,
            "model is normalized to the source path");
    require(std::strcmp(config.items[1].wire_model, "models/props_street/crate.vmdl_c") == 0,
            "wire model keeps the published text");
    require(config.items[0].wire_model[0] == 0, "a light has no wire model");
    require(std::strcmp(config.cache_dir.data(), "C:\\Users\\Test\\cache\\scene_sandbox") == 0,
            "cache dir copied");

    // The raw pointer overload accepts a mapping copy and rejects short input.
    Config copy{};
    require(decode(&block, sizeof(block), copy) && copy.count == 2, "pointer decode");
    require(!decode(&block, sizeof(block) - 1, copy), "short input rejected");

    auto broken = block;
    std::memcpy(broken.header.magic, "DLYSCN02", 8);
    require(!decode(broken, config), "magic is checked");
    broken = block;
    broken.header.abi = 1;  // the pre-softness ABI
    require(!decode(broken, config), "ABI is checked");
    broken = block;
    broken.header.sequence = 3;
    require(!decode(broken, config), "odd sequence is rejected");
    broken = block;
    broken.header.capacity = 32;
    require(!decode(broken, config), "capacity is checked");
    broken = block;
    broken.header.reserved = 1;
    require(!decode(broken, config), "reserved is checked");
    broken = block;
    broken.header.flags = 4;
    require(!decode(broken, config), "unknown header flags");
    broken = block;
    broken.header.count = kMaxItems + 1;
    require(!decode(broken, config), "count is bounded");
    broken = block;
    broken.header.selected = 2;
    require(!decode(broken, config), "selection is bounded");
    broken = block;
    std::memset(broken.header.cache_dir, 'x', sizeof(broken.header.cache_dir));
    require(!decode(broken, config), "cache dir must be NUL-terminated");

    // Per-row validation skips only the bad row.
    auto mixed = block;
    mixed.header.count = 3;
    mixed.rows[2] = light_row(11, kWireOmni);
    mixed.rows[2].color[0] = 2;
    Config partial{};
    require(decode(mixed, partial), "a block with one bad row still decodes");
    require(partial.count == 2 && partial.rejected == 1, "bad row counted, others kept");

    auto duplicate = block;
    duplicate.header.count = 2;
    duplicate.rows[1] = duplicate.rows[0];
    require(decode(duplicate, partial) && partial.count == 1 && partial.rejected == 1,
            "duplicate uid is rejected");

    auto no_name = block;
    std::memset(no_name.rows[0].name, 'n', sizeof(no_name.rows[0].name));
    require(decode(no_name, partial) && partial.count == 1 && partial.rejected == 1,
            "unterminated name is rejected");

    auto bad_model = block;
    std::snprintf(bad_model.rows[1].model, sizeof(bad_model.rows[1].model), "custom/evil.vmdl_c");
    require(decode(bad_model, partial) && partial.count == 1 && partial.rejected == 1,
            "unresolvable model drops only its row");

    auto bad_light = block;
    bad_light.rows[0].light_type = kWireLightTypeCount;
    require(decode(bad_light, partial) && partial.count == 1 && partial.rejected == 1,
            "unknown light type drops the row");

    auto bad_flags = block;
    bad_flags.rows[0].flags = kRowVisible | kRowShadows;  // missing the derived light bit
    require(decode(bad_flags, partial) && partial.count == 1 && partial.rejected == 1,
            "light bit must match the library entry");

    auto bad_cone = block;
    bad_cone.rows[0].inner_cone = 60;
    bad_cone.rows[0].outer_cone = 40;
    require(decode(bad_cone, partial) && partial.count == 1, "outer cone must cover inner");

    auto bad_range = block;
    bad_range.rows[1].scale = 0.01f;
    require(decode(bad_range, partial) && partial.count == 1, "scale range is enforced");

    auto not_finite = block;
    not_finite.rows[0].position[1] = std::numeric_limits<float>::quiet_NaN();
    require(decode(not_finite, partial) && partial.count == 1, "NaN row is rejected");

    // A light row that names a model is tolerated and drops the text.
    auto light_model = block;
    std::snprintf(light_model.rows[0].model, sizeof(light_model.rows[0].model),
                  "models/x.vmdl_c");
    require(decode(light_model, partial) && partial.count == 2 &&
                partial.items[0].model[0] == 0,
            "light model text is ignored");

    // A zeroed page is "not published", never an empty live list.
    SceneSandboxWireBlock zero{};
    require(!decode(zero, config), "zeroed block is not published");
}

void test_model_paths() {
    std::string out;
    require(normalize_vmdl_source_path("models/props_street/crate_01.vmdl_c", out),
            "compiled path accepted");
    require(out == "models/props_street/crate_01.vmdl", ".vmdl_c becomes .vmdl");
    require(normalize_vmdl_source_path("models/props/a/b.vmdl", out), "source path accepted");
    require(out == "models/props/a/b.vmdl", "source path unchanged");
    require(normalize_vmdl_source_path("Models/Props/Crate.VMDL_C", out) &&
                out == "Models/Props/Crate.VMDL",
            "case-insensitive suffix is normalized");
    out = "unchanged";
    for (const char* rejected : {"", "/models/x.vmdl_c", "models\\x.vmdl_c",
                                 "C:/models/x.vmdl", "models/../x.vmdl", "models/./x.vmdl",
                                 "models//x.vmdl_c", "custom/x.vmdl_c", "models/x.vmdl_c.bak",
                                 "models/x.mdl", "models/x.vmdl_cc"}) {
        require(!normalize_vmdl_source_path(rejected, out), rejected);
        require(out == "unchanged", "output untouched on failure");
    }
    char field[kModelBytes]{};
    std::memset(field, 'x', sizeof(field));
    require(normalize_vmdl_source_path("models/street/bin.vmdl_c", field), "field accepted");
    require(std::strcmp(field, "models/street/bin.vmdl") == 0, "field normalized");
    std::string too_long = "models/" + std::string(kModelBytes, 'a') + ".vmdl";
    require(!normalize_vmdl_source_path(too_long, out), "overlong path rejected");
}

void test_light_type_mapping() {
    require(engine_light_type(kWireOmni) == kEngineOmni && kEngineOmni == 1, "omni 0 -> 1");
    require(engine_light_type(kWireSpot) == kEngineSpot && kEngineSpot == 3, "spot 1 -> 3");
    // An engine directional (2) only lights particles; Directional is an
    // ortho beam so the world, props and heroes are lit.
    require(engine_light_type(kWireDirectional) == kEngineOrtho && kEngineDirectional == 2,
            "directional 2 -> ortho 4, never particle-only 2");
    require(engine_light_type(kWireOrtho) == kEngineOrtho && kEngineOrtho == 4, "ortho 3 -> 4");
    require(engine_light_type(kWireBarn) == kEngineOrtho, "barn 4 -> ortho 4, never env box 5");
    require(kEngineEnvironmentBox == 5, "type 5 is the env-map box light");
    require(engine_light_type(kWireLightTypeCount) == 0, "unknown type has no engine value");
    require(engine_light_type(0xFFFFFFFFu) == 0, "huge type has no engine value");

    const std::uint32_t expected[5] = {1, 3, 4, 4, 4};
    for (std::uint32_t wire = 0; wire < 5; ++wire) {
        const auto item = decoded_item(light_row(1, wire));
        unsigned char desc[kLightDescBytes]{};
        require(build_light_desc(item, desc), "every wire type builds a desc");
        std::uint32_t type = 0;
        std::memcpy(&type, desc, 4);
        require(type == expected[wire], "desc type matches the engine order");
    }
}

void test_transform() {
    SceneSandboxWireRow row = prop_row(1, "models/props_street/crate.vmdl_c");
    row.position[0] = 100;
    row.position[1] = 200;
    row.position[2] = 300;
    row.angles[0] = 0;
    row.angles[1] = 90;
    row.angles[2] = 0;
    row.scale = 2;
    const auto item = decoded_item(row);
    Transform transform{};
    require(build_transform(item, transform), "transform builds");
    require(transform.position[0] == 100 && transform.position[1] == 200 &&
                transform.position[2] == 300,
            "position copied");
    require(transform.scale == 2, "scale copied");
    // Source matrix3x4_t stores forward/left/up in columns 0/1/2 scaled by `scale`.
    // At yaw +90: forward = (0, 1, 0), left = (-1, 0, 0), up = (0, 0, 1).
    close_to(transform.matrix[0][0], 0, "forward col x");
    close_to(transform.matrix[1][0], 2, "forward col y scaled");
    close_to(transform.matrix[2][0], 0, "forward col z");
    close_to(transform.matrix[0][1], -2, "left col x scaled");
    close_to(transform.matrix[1][1], 0, "left col y");
    close_to(transform.matrix[1][3], 200, "translation y");
    close_to(transform.matrix[2][2], 2, "up col z scaled");
    close_to(transform.forward[0], 0, "unit forward x");
    close_to(transform.forward[1], 1, "unit forward y");
    const double quat_length =
        std::sqrt(double(transform.quat[0]) * transform.quat[0] +
                  double(transform.quat[1]) * transform.quat[1] +
                  double(transform.quat[2]) * transform.quat[2] +
                  double(transform.quat[3]) * transform.quat[3]);
    close_to(quat_length, 1, "quaternion is unit length");
    // +90 deg yaw about +Z has quat = (0, 0, +sin(45), +cos(45)) and maps (1,0,0) -> (0,1,0).
    close_to(transform.quat[2], std::sqrt(0.5), "yaw quaternion z");
    close_to(transform.quat[3], std::sqrt(0.5), "yaw quaternion w");
    require(transform.quat[3] >= 0, "quaternion is canonical");
    auto quat_rotate = [](const float q[4], const float v[3], float out[3]) {
        const float tx = 2.0f * (q[1] * v[2] - q[2] * v[1]);
        const float ty = 2.0f * (q[2] * v[0] - q[0] * v[2]);
        const float tz = 2.0f * (q[0] * v[1] - q[1] * v[0]);
        out[0] = v[0] + q[3] * tx + (q[1] * tz - q[2] * ty);
        out[1] = v[1] + q[3] * ty + (q[2] * tx - q[0] * tz);
        out[2] = v[2] + q[3] * tz + (q[0] * ty - q[1] * tx);
    };
    const float local_x[3] = {1, 0, 0};
    float rotated_x[3]{};
    quat_rotate(transform.quat, local_x, rotated_x);
    close_to(rotated_x[0], transform.forward[0], "quat rotates +X to forward x");
    close_to(rotated_x[1], transform.forward[1], "quat rotates +X to forward y");
    close_to(rotated_x[2], transform.forward[2], "quat rotates +X to forward z");
    // General pitch/yaw/roll: quaternion and matrix columns must agree on all three axes.
    SceneSandboxWireRow tilted = row;
    tilted.angles[0] = 25;
    tilted.angles[1] = -135;
    tilted.angles[2] = 18;
    tilted.scale = 1;
    Transform tilted_xform{};
    require(build_transform(decoded_item(tilted), tilted_xform), "tilted transform builds");
    for (int axis = 0; axis < 3; ++axis) {
        const float unit[3] = {axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f,
                               axis == 2 ? 1.0f : 0.0f};
        float got[3]{};
        quat_rotate(tilted_xform.quat, unit, got);
        for (int comp = 0; comp < 3; ++comp)
            close_to(got[comp], tilted_xform.matrix[comp][axis],
                     "quaternion matches matrix column", 1e-4);
    }

    unsigned char bytes[48]{};
    require(write_matrix3x4(transform, bytes), "matrix writes");
    require(std::memcmp(bytes, transform.matrix, sizeof(bytes)) == 0, "matrix bytes");
    require(!write_matrix3x4(transform, nullptr), "null output rejected");

    // Identity orientation with unit scale and zero angles.
    row.angles[0] = row.angles[1] = row.angles[2] = 0;
    row.scale = 1;
    const auto identity = decoded_item(row);
    Transform basic{};
    require(build_transform(identity, basic), "identity transform");
    close_to(basic.quat[3], 1, "identity quaternion w");
    close_to(basic.quat[0] + basic.quat[1] + basic.quat[2], 0, "identity quaternion xyz");
    close_to(basic.matrix[0][0], 1, "identity forward");
    close_to(basic.matrix[1][1], 1, "identity left");
    close_to(basic.matrix[2][2], 1, "identity up");

    // Out-of-range transforms fail closed.
    auto invalid = identity;
    invalid.scale = 0.01f;
    require(!build_transform(invalid, basic), "small scale rejected");
    invalid = identity;
    invalid.position[0] = 2.0e6f;
    require(!build_transform(invalid, basic), "huge position rejected");
}

void test_light_desc() {
    auto row = light_row(3, kWireSpot);
    const auto item = decoded_item(row);
    unsigned char desc[kLightDescBytes]{};
    std::memset(desc, 0xA5, sizeof(desc));
    require(build_light_desc(item, desc), "spot desc builds");
    std::uint32_t type = 0;
    std::memcpy(&type, desc, 4);
    require(type == kEngineSpot, "spot is engine type 3");
    float color[3]{};
    std::memcpy(color, desc + 0x04, sizeof(color));
    // Local lights convert sRGB color to linear and scale by intensity*10000 (100-unit reference).
    close_to(color[0], srgb_to_linear(1.0f) * 20000.0f, "color r scaled by intensity and attenuation", 1e-2);
    close_to(color[1], srgb_to_linear(0.5f) * 20000.0f, "color g scaled by intensity and attenuation", 1e-2);
    close_to(color[2], srgb_to_linear(0.25f) * 20000.0f, "color b scaled by intensity and attenuation", 1e-2);
    float atten[3]{};
    std::memcpy(atten, desc + 0x24, sizeof(atten));
    close_to(atten[0], 0.0, "local constant attenuation");
    close_to(atten[1], 0.0, "local linear attenuation");
    close_to(atten[2], 1.0, "local quadratic attenuation");
    float world_pos[3]{};
    std::memcpy(world_pos, desc + 0x98, sizeof(world_pos));
    close_to(world_pos[0], 10, "world position x at +0x98");
    close_to(world_pos[1], 20, "world position y at +0x9C");
    close_to(world_pos[2], 30, "world position z at +0xA0");
    close_to(desc[0x74], 0xFF, "light uses the dynamic shadow channel");
    close_to(desc[0x78], 1, "light render diffuse");
    close_to(desc[0x79], 1, "light render specular");
    close_to(desc[0x7A], 1, "light render transmissive");
    require(desc[0x3D] == 1, "cast shadows");
    std::int32_t cookie = 0;
    std::memcpy(&cookie, desc + 0x38, 4);
    require(cookie == -1, "no light cookie");
    float bounds_min[3]{}, bounds_max[3]{};
    std::memcpy(bounds_min, desc + 0xD4, sizeof(bounds_min));
    std::memcpy(bounds_max, desc + 0xE0, sizeof(bounds_max));
    close_to(bounds_min[0], 10.0 - row.radius, "bounds min x");
    close_to(bounds_max[0], 10.0 + row.radius, "bounds max x");

    normalize_light_desc(desc);
    float inner_cos = 0, outer_cos = 0, clamped_cos = 0, cosine_scale = 0;
    std::memcpy(&inner_cos, desc + 0xBC, 4);
    std::memcpy(&outer_cos, desc + 0xC0, 4);
    std::memcpy(&clamped_cos, desc + 0xC4, 4);
    std::memcpy(&cosine_scale, desc + 0xC8, 4);
    close_to(inner_cos, std::cos(20.0 * 3.14159265358979323846 / 180.0), "inner cosine (+0x30)",
             1e-5);
    close_to(outer_cos, std::cos(50.0 * 3.14159265358979323846 / 180.0), "outer cosine (+0x34)",
             1e-5);
    close_to(clamped_cos, std::cos(50.0 * 3.14159265358979323846 / 180.0), "clamped cosine",
             1e-5);
    close_to(cosine_scale, 1.0 / (inner_cos - outer_cos), "cosine scale 1/(cos(inner)-cos(outer))",
             1e-5);
    std::uint32_t flags = 0;
    std::memcpy(&flags, desc + 0xD0, 4);
    require((flags & 0x8) != 0, "flag bit 3 always set");
    require((flags & 0x7) == 0x4, "quadratic attenuation bit set");
    std::memcpy(&type, desc, 4);
    require(type == kEngineSpot, "normalize keeps the type");
    float direction[3]{};
    std::memcpy(direction, desc + 0xA4, sizeof(direction));
    close_to(direction[0], 1, "spot direction is forward at yaw 0");
    close_to(direction[2], 0, "spot direction z");

    // Outer cone above 89.9 clamps cleanly.
    auto wide = row;
    wide.outer_cone = 89.5f;
    wide.inner_cone = 89.0f;
    require(build_light_desc(decoded_item(wide), desc), "wide desc builds");
    normalize_light_desc(desc);
    std::memcpy(&clamped_cos, desc + 0xC4, 4);
    close_to(clamped_cos, std::cos(89.5 * 3.14159265358979323846 / 180.0),
             "clamped cosine follows outer cone", 1e-6);
    float over = 95.0f;
    std::memcpy(desc + 0x34, &over, 4);
    normalize_light_desc(desc);
    std::memcpy(&clamped_cos, desc + 0xC4, 4);
    close_to(clamped_cos, std::cos(89.9 * 3.14159265358979323846 / 180.0),
             "clamped cosine uses 89.9", 1e-6);

    // Directional is a sun-like ortho beam: constant attenuation, the forward
    // (beam) direction, the widest square aperture, one full shadow map and
    // the longest reach whatever its Radius.
    const auto directional = decoded_item(light_row(4, kWireDirectional));
    require(build_light_desc(directional, desc), "directional desc builds");
    normalize_light_desc(desc);
    std::memcpy(direction, desc + 0xA4, sizeof(direction));
    close_to(direction[0], 1, "directional keeps the forward beam direction");
    std::memcpy(&flags, desc + 0xD0, 4);
    require((flags & 0x7) == 0x1, "directional uses constant attenuation");
    {
        float width = 0, height = 0, range = 0, red = 0;
        std::int32_t shadow_w = 0, shadow_h = 0;
        std::memcpy(&width, desc + kLightDescOrthoWidth, 4);
        std::memcpy(&height, desc + kLightDescOrthoHeight, 4);
        std::memcpy(&shadow_w, desc + kLightDescShadowWidth, 4);
        std::memcpy(&shadow_h, desc + kLightDescShadowHeight, 4);
        std::memcpy(&range, desc + 0x1C, 4);
        std::memcpy(&red, desc + 0x04, 4);
        require(width == kLightApertureMax && height == kLightApertureMax,
                "directional uses the widest aperture");
        require(shadow_w == kLightShadowResolution && shadow_h == kLightShadowResolution,
                "directional renders one full shadow map");
        require(range == kDirectionalReach, "directional reaches the longest range");
        require(red > 0.0f, "a visible directional light emits");
    }

    // Ortho and barn are parallel beams: constant attenuation, the forward
    // (beam) direction, and a non-zero aperture at +0x84/+0x88.
    for (std::uint32_t wire : {kWireOrtho, kWireBarn}) {
        const auto rect = decoded_item(light_row(7, wire));
        require(build_light_desc(rect, desc), "rect light desc builds");
        normalize_light_desc(desc);
        std::memcpy(direction, desc + 0xA4, sizeof(direction));
        close_to(direction[0], 1, "rect light keeps the forward direction");
        std::memcpy(&flags, desc + 0xD0, 4);
        require((flags & 0x7) == 0x1, "rect light uses constant attenuation");
        float aperture[2]{};
        std::memcpy(aperture, desc + kLightDescOrthoWidth, sizeof(aperture));
        require(aperture[0] >= kLightApertureMin && aperture[1] >= kLightApertureMin,
                "rect light aperture is never zero");
    }

    // Barn bounds span +/- radius around position.
    auto barn_row = light_row(5, kWireBarn);
    barn_row.position[0] = 0;
    barn_row.position[1] = 0;
    barn_row.position[2] = 0;
    barn_row.radius = 100;
    const auto barn = decoded_item(barn_row);
    require(build_light_desc(barn, desc), "barn desc builds");
    float end[3]{};
    std::memcpy(end, desc + 0xE0, sizeof(end));
    close_to(end[0], 100, "barn bounds max x");

    // Props have no light desc.
    require(!build_light_desc(decoded_item(prop_row(6, "models/x.vmdl_c")), desc),
            "prop has no light desc");
}

void test_owner_policy() {
    auto row = prop_row(1, "models/props_street/crate.vmdl_c");
    row.flags = kRowVisible;  // include_in_players clear
    const auto item = decoded_item(row);
    require(owner_handle(item, 0x1234) == kNoOwner, "players matte is opt-in");
    require(owner_handle(item, kNoOwner) == kNoOwner, "no owner by default");
    require(kNoOwner == 0xFFFFFFFFu, "engine none constant");
    auto player = row;
    player.flags = kRowVisible | kRowPlayers;
    const auto player_item = decoded_item(player);
    require(owner_handle(player_item, 0x1234) == 0x1234, "opt-in receives the target");
    require(owner_handle(player_item, kNoOwner) == kSandboxPlayersOwner,
            "an opted-in row without a target carries the reserved sandbox owner");
    require(kSandboxPlayersOwner == 0xFFFFFFFEu && kSandboxPlayersOwner != kNoOwner,
            "reserved sandbox owner constant");
    require(owner_handle(item, kSandboxPlayersOwner) == kNoOwner,
            "a row without include_in_players never joins the matte");
    require(player_item.include_in_players() && !item.include_in_players(), "row flag");
}

LiveItem applied(const Item& item) {
    LiveItem live{};
    live.uid = item.uid;
    live.flags = item.flags;
    live.light_type = item.light_type;
    for (int index = 0; index < 3; ++index) {
        live.position[index] = item.position[index];
        live.angles[index] = item.angles[index];
        live.color[index] = item.color[index];
    }
    live.scale = item.scale;
    live.intensity = item.intensity;
    live.radius = item.radius;
    live.inner_cone = item.inner_cone;
    live.outer_cone = item.outer_cone;
    live.softness = item.softness;
    std::memcpy(live.model, item.model, sizeof(live.model));
    live.is_light = item.is_light;
    live.state = LiveState::Spawned;
    return live;
}

void test_drag_override() {
    Config config{};
    config.count = 2;
    config.items[0].uid = 7;
    config.items[0].position[0] = 10;
    config.items[0].angles[1] = 30;
    config.items[0].scale = 1;
    config.items[1].uid = 9;
    config.items[1].position[0] = -4;
    const float position[3] = {120.5f, -33.25f, 44.0f};
    const float angles[3] = {12.0f, 205.0f, -45.0f};
    require(apply_drag_override(config, 7, position, angles, 2.5f), "drag override applies");
    close_to(config.items[0].position[0], 120.5, "override x");
    close_to(config.items[0].position[1], -33.25, "override y");
    close_to(config.items[0].position[2], 44.0, "override z");
    close_to(config.items[0].angles[1], 205.0, "override yaw");
    close_to(config.items[0].scale, 2.5, "override scale");
    close_to(config.items[1].position[0], -4.0, "other rows untouched");
    // Bounded and finite: the runtime never forwards a garbage pose.
    const float huge[3] = {1.0e30f, -1.0e30f, 0.0f};
    require(apply_drag_override(config, 9, huge, angles, 1.0e9f), "override clamps");
    require(config.items[1].position[0] == kPositionLimit &&
                config.items[1].position[1] == -kPositionLimit &&
                config.items[1].scale == kScaleMax,
            "override honours the editor limits");
    const float not_finite[3] = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};
    require(!apply_drag_override(config, 7, not_finite, angles, 1.0f),
            "override rejects NaN");
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    require(!apply_drag_override(config, 7, zero, angles, 0.0f),
            "override rejects a zero scale");
    require(!apply_drag_override(config, 404, position, angles, 1.0f),
            "override ignores an unknown uid");
}

// Retired light-mode bits 5..6: Source 2's dynamic light binner ignores the
// desc's diffuse / specular split on live lights, so a row carrying the bits
// (an older shot) still decodes, the bits are dropped, and every light writes
// diffuse, specular and transmissive together.
void test_light_mode() {
    require(kRowFlagMask == (31u | kRowPlume | kRowVolumetricFog | kRowAttachCamera |
                             kRowNaturalFalloff | kRowFogVolume | kRowCustomMesh |
                             kRowHeroIsolationLight) &&
                kRowRetiredLightMode == 96 && (kRowFlagMask & kRowRetiredLightMode) == 0,
            "bits 5..6 are retired and never reused");
    alignas(16) unsigned char desc[kLightDescBytes]{};
    alignas(16) unsigned char legacy[kLightDescBytes]{};
    for (std::uint32_t wire : {kWireDirectional, kWireOrtho, kWireSpot, kWireOmni, kWireBarn}) {
        const auto base_row = light_row(3, wire);
        require(build_light_desc(decoded_item(base_row), legacy), "light desc builds");
        require(legacy[0x78] == 1 && legacy[0x79] == 1 && legacy[0x7A] == 1,
                "a visible light renders diffuse and specular");
        for (std::uint32_t bits : {32u, 64u, 96u}) {
            auto row = base_row;
            row.flags |= bits;
            Item item{};
            require(decode_row(row, item), "retired light-mode bits still decode");
            require((item.flags & kRowRetiredLightMode) == 0, "retired bits are dropped");
            require(build_light_desc(item, desc), "retired-bit desc builds");
            require(std::memcmp(desc, legacy, kLightDescBytes) == 0,
                    "retired bits never change the desc");
        }
        auto hidden = base_row;
        hidden.flags &= ~kRowVisible;
        require(build_light_desc(decoded_item(hidden), desc), "hidden desc builds");
        require(desc[0x78] == 0 && desc[0x79] == 0 && desc[0x7A] == 0,
                "a hidden light renders nothing");
    }
    Item item{};
    auto stray = light_row(7, kWireDirectional);
    stray.flags |= 128u;
    require(!decode_row(stray, item), "bit 7 stays unknown");

    // A retired bit alone never re-applies a live light.
    Config desired{};
    desired.items[0] = decoded_item(light_row(1, kWireDirectional));
    desired.count = 1;
    LiveItem live[1] = {applied(desired.items[0])};
    auto retired = light_row(1, kWireDirectional);
    retired.flags |= 32u;
    desired.items[0] = decoded_item(retired);
    require(reconcile(desired, live, 1, 7, 7).empty(), "retired bits are a no-op");

    // Soft reflection preset: capped, stable on repeat, 0 keeps a dark light.
    close_to(soft_reflection_intensity(9.0f), kSoftReflectionIntensityCap, "cap applies");
    close_to(soft_reflection_intensity(0.75f), 0.75, "a subtle light keeps its intensity");
    close_to(soft_reflection_intensity(0.0f), 0.0, "a dark light keeps 0");
    close_to(kSoftReflectionSoftness, 0.85, "soft reflection softness");
}

SceneSandboxWireRow plume_row(std::uint32_t uid) {
    SceneSandboxWireRow row{};
    row.uid = uid;
    row.flags = kRowVisible | kRowPlume;
    row.library_index = kPlumeIndex;
    row.position[0] = 100;
    row.position[1] = -40;
    row.position[2] = 500;
    row.angles[0] = -90; // straight up
    row.scale = 1;
    row.color[0] = 0.76f;
    row.color[1] = 0.80f;
    row.color[2] = 0.86f;
    row.intensity = 1.0f;
    row.radius = 320;
    row.outer_cone = 63.3f;
    row.softness = 0.325f;
    std::snprintf(row.name, sizeof(row.name), "plume %u", uid);
    return row;
}

float desc_f32(const unsigned char* desc, std::size_t offset);
std::uint32_t desc_u32(const unsigned char* desc, std::size_t offset) {
    std::uint32_t value = 0;
    std::memcpy(&value, desc + offset, sizeof(value));
    return value;
}

void test_plumes() {
    require(kPlumeIndex == 15 && kFogVolumeIndex == 16 && kCustomMeshIndex == 17 &&
                kText3dIndex == kLibraryCount - 1 && kPlacePlume == 5 &&
                kMaxPlumes == 16 && kMaxFogVolumes == 16,
            "plume is 15, fog_volume is 16, custom_mesh is 17, text3d is last, 16 plumes/fogs max");
    const Item plume = decoded_item(plume_row(5));
    require(plume.plume() && !plume.is_light && !plume.rig(), "a plume row decodes as a plume");
    require(!spawnable(plume), "a plume never spawns an engine object");
    require(plume.wire_model[0] == 0, "a plume has no model");
    close_to(plume.softness, 0.325, "a plume keeps its jet speed in softness");

    Item item{};
    auto missing_bit = plume_row(5);
    missing_bit.flags &= ~kRowPlume;
    require(!decode_row(missing_bit, item), "the plume entry needs the plume bit");
    auto stray_bit = prop_row(6, "models/props_street/crate.vmdl_c");
    stray_bit.flags |= kRowPlume;
    require(!decode_row(stray_bit, item), "the plume bit needs the plume entry");
    auto rigged = plume_row(5);
    rigged.flags |= kRowRig;
    require(!decode_row(rigged, item), "a plume is never a rig");
    auto fogged = plume_row(5);
    fogged.flags |= kRowVolumetricFog;
    require(!decode_row(fogged, item), "only a light scatters in volumetric fog");
    auto modelled = plume_row(5);
    std::snprintf(modelled.model, sizeof(modelled.model), "models/props_street/crate.vmdl");
    require(decode_row(modelled, item) && item.model[0] == 0, "a plume ignores model text");

    // The emitter: straight up, the defaults' jet / density / cone, a band
    // 2.5 radii either side of the plume (heights over local floor 0).
    env::DirectionalEmitter emitter{};
    require(build_directional_emitter(plume, 0.0f, emitter), "the emitter builds");
    close_to(emitter.world_pos[0], 100, "emitter x");
    close_to(emitter.world_pos[2], 500, "emitter z");
    close_to(emitter.dir_norm[2], 1.0, "pitch -90 jets straight up", 1e-4);
    close_to(emitter.radius, 320, "emitter radius");
    close_to(emitter.jet_speed, 650, "0.325 x 2000 u/s", 1e-3);
    close_to(emitter.density, 1.0, "emitter density");
    close_to(emitter.cone_cos, std::cos(63.3 * 3.14159265358979 / 180.0), "cone cosine", 1e-5);
    close_to(emitter.height_min, 500 - 800, "band bottom");
    close_to(emitter.height_max, 500 + 800, "band top");
    close_to(emitter.active_weight, 1.0, "active");
    require(build_directional_emitter(plume, 450.0f, emitter), "a floor rebases the band");
    close_to(emitter.height_min, 50 - 800, "band over the floor");
    rebase_emitter_floor(emitter, std::numeric_limits<float>::quiet_NaN());
    close_to(emitter.height_min, 50 - 800, "a NaN floor is ignored");

    auto omni = plume_row(5);
    omni.outer_cone = 89.5f;
    require(build_directional_emitter(decoded_item(omni), 0.0f, emitter) &&
                emitter.cone_cos == -1.0f,
            "89.5 degrees spreads every way");
    auto wild = plume_row(5);
    wild.intensity = 9.0f; // beyond the density range (still a valid row)
    wild.radius = 4000;
    wild.softness = 1.0f;
    require(build_directional_emitter(decoded_item(wild), 0.0f, emitter), "wild plume builds");
    close_to(emitter.density, kPlumeDensityMax, "density clamps to 4");
    close_to(emitter.radius, kPlumeRadiusMax, "radius clamps to 2048");
    close_to(emitter.jet_speed, kPlumeJetMax, "jet clamps to 2000");
    auto hidden = plume_row(5);
    hidden.flags &= ~kRowVisible;
    require(!build_directional_emitter(decoded_item(hidden), 0.0f, emitter),
            "a hidden plume emits nothing");
    require(!build_directional_emitter(decoded_item(light_row(1, kWireSpot)), 0.0f, emitter),
            "a light is no emitter");

    // collect_plume_emitters: visible plumes in row order, capped.
    Config config{};
    config.items[0] = decoded_item(light_row(1, kWireSpot));
    config.items[1] = decoded_item(plume_row(2));
    config.items[2] = decoded_item(hidden);
    config.items[3] = decoded_item(omni);
    config.items[2].uid = 3;
    config.items[3].uid = 4;
    config.count = 4;
    env::DirectionalEmitter out[env::kMaxFluidEmitters]{};
    require(collect_plume_emitters(config, out, env::kMaxFluidEmitters) == 2, "two visible plumes");
    require(out[1].cone_cos == -1.0f, "row order is kept");
    require(collect_plume_emitters(config, out, 1) == 1, "capacity caps the list");
    require(collect_plume_emitters(config, nullptr, 4) == 0, "no output, no emitters");

    // A plume edit never asks the engine for anything.
    Config desired{};
    desired.items[0] = plume;
    desired.count = 1;
    const Plan plan = reconcile(desired, nullptr, 0, 7, 7);
    require(plan.create_count == 0, "a plume is never created in the engine");
}

void test_volumetric_fog_and_light_ext() {
    // Volumetric fog: off keeps kBarnTypeNoFog set (the legacy flags).
    require((barn_type_flags(0) & kBarnTypeNoFog) != 0, "fog off sets NoFog");
    require((barn_type_flags(kBarnTypeNoFog, true) & kBarnTypeNoFog) == 0, "fog on clears it");
    require(barn_type_flags(0x1234) == barn_type_flags(0x1234, false), "the default is off");
    auto row = light_row(9, kWireSpot);
    row.flags |= kRowVolumetricFog;
    const Item fog = decoded_item(row);
    require(fog.volumetric_fog(), "a light keeps its fog bit");
    BarnLight barn{};
    require(build_barn_light(fog, barn) && barn.volumetric_fog, "the barn light scatters");
    require(build_barn_light(decoded_item(light_row(9, kWireSpot)), barn) && !barn.volumetric_fog,
            "fog is off by default");
    Config desired{};
    desired.items[0] = decoded_item(light_row(9, kWireSpot));
    desired.count = 1;
    LiveItem live[1] = {applied(desired.items[0])};
    desired.items[0] = fog;
    Plan plan = reconcile(desired, live, 1, 7, 7);
    require(plan.light_count + plan.flags_count >= 1 && plan.create_count == 0,
            "toggling fog re-applies the live light in place");

    // Barn projector: explicit defaults are the legacy desc bit for bit.
    const float colour[3] = {1, 0.5f, 0.25f};
    unsigned char legacy[kBarnDescBytes]{}, same[kBarnDescBytes]{}, desc[kBarnDescBytes]{};
    require(generate_barn_projector_desc(colour, 640, 30, 20, 0.1f, legacy, 0.4f),
            "legacy barn desc");
    require(generate_barn_projector_desc(colour, 640, 30, 20, 0.1f, same, 0.4f, kSoftYLinked, 1.0f),
            "explicit default barn desc");
    require(std::memcmp(legacy, same, sizeof(legacy)) == 0, "defaults are bit-identical");
    require(desc_u32(legacy, 0xA0) == desc_u32(legacy, 0xA4), "linked Y follows X");
    close_to(desc_f32(legacy, 0x9C), 1.0, "luminaire 1 is legacy");
    require(generate_barn_projector_desc(colour, 640, 30, 20, 0.1f, desc, 0.4f, 0.0f, 2.5f),
            "independent barn desc");
    require(desc_u32(desc, 0xA0) == desc_u32(legacy, 0xA0), "Soft X is unchanged");
    require(desc_u32(desc, 0xA4) == 0x3F7FFFFEu, "Soft Y 0 keeps the vertical side hard");
    close_to(desc_f32(desc, 0x9C), 2.5, "luminaire scale lands at +0x9C");
    require(generate_barn_projector_desc(colour, 640, 30, 20, 0.1f, desc, 0.4f, 0.9f, 20.0f),
            "clamped barn desc");
    require(desc_u32(desc, 0xA4) != desc_u32(legacy, 0xA4), "Soft Y feathers on its own");
    close_to(desc_f32(desc, 0x9C), kLuminaireScaleMax, "luminaire clamps to 10");
    require(!generate_barn_projector_desc(colour, 640, 30, 20, 0.1f, desc, 0.4f, 1.5f, 1.0f),
            "Soft Y beyond 1 is refused");
    close_to(clamp_luminaire_scale(std::numeric_limits<float>::infinity()), 1.0,
             "a non-finite luminaire reads as 1");

    // DLYLGT01: applies to lights by uid; a bad header changes nothing.
    Config config{};
    config.items[0] = decoded_item(light_row(1, kWireBarn));
    config.items[1] = decoded_item(prop_row(2, "models/props_street/crate.vmdl_c"));
    config.items[2] = decoded_item(light_row(3, kWireOmni));
    config.count = 3;
    LightExtBlock ext{};
    std::memcpy(ext.header.magic, kLightExtMagic, sizeof(kLightExtMagic));
    ext.header.abi = kLightExtAbi;
    ext.header.sequence = 4;
    ext.header.count = 4;
    ext.rows[0] = {1, 0.25f, 3.0f, 0.0f};
    ext.rows[1] = {2, 0.5f, 2.0f, 0.0f};          // a prop: skipped
    ext.rows[2] = {3, kSoftYLinked, 20.0f, 0.0f}; // luminaire out of range: skipped
    ext.rows[3] = {99, 0.5f, 2.0f, 0.0f};         // unknown uid: skipped
    auto bad = ext;
    bad.header.sequence = 5;
    require(!apply_light_ext(bad, config), "an odd sequence is refused");
    bad = ext;
    bad.header.magic[7] = '2';
    require(!apply_light_ext(bad, config), "the magic is checked");
    require(config.items[0].soft_y == kSoftYLinked && config.items[0].luminaire_scale == 1.0f,
            "a refused block changes nothing");
    require(apply_light_ext(ext, config), "the block applies");
    close_to(config.items[0].soft_y, 0.25, "barn Soft Y");
    close_to(config.items[0].luminaire_scale, 3.0, "barn luminaire");
    require(config.items[1].soft_y == kSoftYLinked, "a prop keeps the defaults");
    require(config.items[2].luminaire_scale == 1.0f, "an out-of-range row is skipped");
    // A soft_y or luminaire change re-applies the live light.
    Config before{};
    before.items[0] = decoded_item(light_row(1, kWireBarn));
    before.count = 1;
    LiveItem shown[1] = {applied(before.items[0])};
    before.items[0].luminaire_scale = 3.0f;
    plan = reconcile(before, shown, 1, 7, 7);
    require(plan.light_count == 1 && plan.create_count == 0, "luminaire re-applies in place");
}

void test_reconciler() {
    Config desired{};
    SceneSandboxWireRow rows[2] = {light_row(1, kWireSpot),
                                   prop_row(2, "models/props_street/crate.vmdl_c")};
    desired.items[0] = decoded_item(rows[0]);
    desired.items[1] = decoded_item(rows[1]);
    desired.count = 2;

    // Everything is new: two creates, no deletes.
    Plan plan = reconcile(desired, nullptr, 0, 7, 7);
    require(plan.create_count == 2 && plan.delete_count == 0 && !plan.world_reset,
            "new list creates");

    // Unchanged list: nothing to do.
    LiveItem live[2] = {applied(desired.items[0]), applied(desired.items[1])};
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.empty(), "unchanged list is a no-op");

    // Transform-only change.
    desired.items[1].position[0] = 55;
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.transform_count == 1 && plan.transforms[0] == 2 && plan.light_count == 0 &&
                plan.flags_count == 0,
            "position updates the transform only");
    live[1] = applied(desired.items[1]);
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.empty(), "applied transform settles");

    // Light parameter and position changes update via plan.lights, never plan.transforms.
    desired.items[0].intensity = 9;
    desired.items[0].inner_cone = 25;
    desired.items[0].position[0] = 42;
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.light_count == 1 && plan.lights[0] == 1 && plan.transform_count == 0,
            "light transform and parameters update via light path only");
    live[0] = applied(desired.items[0]);

    // Light type change recreates the engine object (CSceneLightObject vs Barn).
    desired.items[0].light_type = kWireBarn;
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.delete_count == 1 && plan.deletes[0] == 1 && plan.create_count == 1 &&
                plan.creates[0] == 1,
            "light type change recreates the light object");
    live[0] = applied(desired.items[0]);

    // Flags only.
    desired.items[1].flags = kRowVisible | kRowPlayers;
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.flags_count == 1 && plan.flags[0] == 2, "flags update");
    live[1] = applied(desired.items[1]);

    // Model swap is a delete + create of the same uid, delete listed first.
    const auto old_model = desired.items[1];
    std::snprintf(desired.items[1].model, sizeof(desired.items[1].model),
                  "models/props_street/barrel.vmdl");
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.delete_count == 1 && plan.deletes[0] == 2 && plan.create_count == 1 &&
                plan.creates[0] == 2,
            "model swap recreates the object");
    live[1] = applied(desired.items[1]);

    // A row disappearing deletes its handle.
    desired.count = 1;
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.delete_count == 1 && plan.deletes[0] == 2 && plan.create_count == 0,
            "removed row deletes");
    desired.count = 2;
    desired.items[1] = old_model;

    // A proxy-only prop is not spawned and an existing handle is deleted.
    desired.items[1].model[0] = 0;
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.delete_count == 1 && plan.deletes[0] == 2, "proxy-only prop deletes");
    require(!spawnable(desired.items[1]), "proxy-only prop is not spawnable");

    // A failed model is left alone until the item changes.
    LiveItem failed = applied(desired.items[1]);
    failed.state = LiveState::Failed;
    failed.model[0] = 'x';
    failed.model[1] = 0;
    desired.items[1].model[0] = 'x';
    desired.items[1].model[1] = 0;
    live[1] = failed;
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.empty(), "failed row does not spin");

    // Restore the crate so the world reset covers both kinds.
    desired.items[1] = old_model;
    live[1] = applied(old_model);
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.empty(), "restored row settles");

    // World generation bump recreates everything and asks for a reset.
    plan = reconcile(desired, live, 2, 7, 8);
    require(plan.world_reset, "generation bump resets the world");
    require(plan.delete_count == 2 && plan.create_count == 2,
            "reset deletes all and creates every spawnable row");
    require(plan.creates[0] == 1 && plan.creates[1] == 2, "both rows recreated");

    // A live handle already in the rebuilt world is adopted without a delete.
    plan = reconcile(desired, live, 2, 8, 8);
    require(!plan.world_reset && plan.empty(), "matching generation settles");

    // A handle that did not survive the rebuild is created again.
    plan = reconcile(desired, live, 1, 8, 8);
    require(plan.create_count == 1 && plan.creates[0] == 2,
            "rebuilt world creates the missing prop");

    // Empty desired list deletes every handle.
    Config empty{};
    plan = reconcile(empty, live, 2, 8, 8);
    require(plan.delete_count == 2 && plan.create_count == 0, "empty list deletes all");
}

void test_drag_override_reconcile() {
    // The runtime merges an overlay drag into a private copy of the desired list
    // and reconciles; these are the two rows a gesture can touch.
    Config published{};
    SceneSandboxWireRow rows[2] = {light_row(1, kWireSpot),
                                   prop_row(2, "models/props_street/crate.vmdl_c")};
    published.items[0] = decoded_item(rows[0]);
    published.items[1] = decoded_item(rows[1]);
    published.count = 2;
    published.sequence = 11;
    LiveItem live[2] = {applied(published.items[0]), applied(published.items[1])};
    require(reconcile(published, live, 2, 3, 3).empty(), "published rows are already applied");

    // A prop drag moves that row through the transform path only.
    Config dragged = published;
    const float prop_position[3] = {published.items[1].position[0] + 48.0f,
                                    published.items[1].position[1] - 12.0f,
                                    published.items[1].position[2] + 6.0f};
    const float prop_angles[3] = {0.0f, 15.0f, 0.0f};
    require(apply_drag_override(dragged, 2, prop_position, prop_angles, 1.25f),
            "the prop drag override applies");
    Plan plan = reconcile(dragged, live, 2, 3, 3);
    require(plan.transform_count == 1 && plan.transforms[0] == 2 && plan.light_count == 0 &&
                plan.delete_count == 0 && plan.create_count == 0,
            "a prop drag updates only that prop's transform");
    close_to(dragged.items[1].position[0], prop_position[0], "the drag pose reaches the prop");
    close_to(dragged.items[1].scale, 1.25, "the drag scale reaches the prop");
    live[1] = applied(dragged.items[1]);
    require(reconcile(dragged, live, 2, 3, 3).empty(), "the stepped prop pose settles");

    // Reverting to the published pose moves the same handle back.
    plan = reconcile(published, live, 2, 3, 3);
    require(plan.transform_count == 1 && plan.transforms[0] == 2,
            "reverting a prop drag republishes the published pose");
    live[1] = applied(published.items[1]);
    require(reconcile(published, live, 2, 3, 3).empty(), "the reverted prop settles");

    // A light drag updates through the light path (engine desc), never the
    // transform path, and reverts the same way.
    Config dragged_light = published;
    const float light_position[3] = {published.items[0].position[0] - 30.0f,
                                     published.items[0].position[1] + 24.0f,
                                     published.items[0].position[2] + 12.0f};
    const float light_angles[3] = {35.0f, 210.0f, 0.0f};
    require(apply_drag_override(dragged_light, 1, light_position, light_angles, 1.0f),
            "the light drag override applies");
    plan = reconcile(dragged_light, live, 2, 3, 3);
    require(plan.light_count == 1 && plan.lights[0] == 1 && plan.transform_count == 0 &&
                plan.delete_count == 0 && plan.create_count == 0,
            "a light drag updates only that light's parameters");
    close_to(dragged_light.items[0].position[1], light_position[1],
             "the drag pose reaches the light");
    close_to(dragged_light.items[0].angles[1], light_angles[1], "the drag yaw reaches the light");
    live[0] = applied(dragged_light.items[0]);
    require(reconcile(dragged_light, live, 2, 3, 3).empty(), "the stepped light pose settles");

    plan = reconcile(published, live, 2, 3, 3);
    require(plan.light_count == 1 && plan.lights[0] == 1 && plan.transform_count == 0,
            "reverting a light drag republishes the published pose");
    live[0] = applied(published.items[0]);
    require(reconcile(published, live, 2, 3, 3).empty(), "the reverted light settles");
}

void test_shadow_flags() {
    // Props: the client model-entity mask, with bit 38 as the shadow caster.
    static_assert(prop_type_flags(true) == 0x4100000001ULL, "shadow-casting prop mask");
    static_assert(prop_type_flags(false) == 0x0100000001ULL, "no-shadow prop mask");
    static_assert(kPropTypeCastShadows == (1ULL << 38), "bit 38 is the caster bit");
    // A live toggle flips only bit 38 and keeps engine-owned bits intact.
    const std::uint64_t engine = 0x2000000000000000ULL | 0x4100000001ULL | 0x400000ULL;
    require(apply_prop_shadow_flag(engine, false) == (engine & ~(1ULL << 38)),
            "toggle off clears only bit 38");
    require(apply_prop_shadow_flag(apply_prop_shadow_flag(engine, false), true) == engine,
            "toggle on restores the original mask");
    require(apply_prop_shadow_flag(engine, true) == engine, "toggle on is idempotent");

    // Props are created with the client model-entity object flags (bit 37).
    static_assert(kPropObjectFlags == (1ULL << 37), "client prop object flags");

    // Drop shadow decal: the owner marker never collides with the caster bit,
    // and the caster toggle keeps a live decal's marker.
    static_assert(kDropShadowOwnerBit == 0x0100000000000000ULL, "bit 56 owner marker");
    static_assert(kDropShadowDecalTypeFlags == 0x0080100000000000ULL, "client decal type flags");
    require(apply_prop_shadow_flag(engine | kDropShadowOwnerBit, false) & kDropShadowOwnerBit,
            "caster toggle keeps the drop shadow marker");
    using DA = DropShadowAction;
    require(drop_shadow_action(true, true, true, true, false) == DA::Update, "new decal");
    require(drop_shadow_action(true, true, true, true, true) == DA::Update, "decal follows");
    require(drop_shadow_action(true, true, true, false, true) == DA::Destroy, "cast off drops");
    require(drop_shadow_action(true, true, false, true, true) == DA::Destroy, "hide drops");
    require(drop_shadow_action(true, true, false, false, false) == DA::Keep, "hidden, none");
    require(drop_shadow_action(false, true, true, true, false) == DA::Keep, "unreviewed client");
    require(drop_shadow_action(false, true, true, true, true) == DA::Destroy,
            "unreviewed client never keeps one");
    require(drop_shadow_action(true, false, true, true, false) == DA::Keep, "lights never");
    require(drop_shadow_action(true, false, true, true, true) == DA::Destroy, "failed row drops");

    // Visible OFF clears only the object draw bit; ON restores it.
    static_assert(kObjectFlagVisible == 0x2ULL, "object flag bit 1 is the draw switch");
    const std::uint64_t created = 0x2000000007ULL;  // live crate +0x90
    require(apply_object_visible_flag(created, false) == 0x2000000005ULL, "hide clears bit 1");
    require(apply_object_visible_flag(apply_object_visible_flag(created, false), true) == created,
            "show restores the created flags");
    require(apply_object_visible_flag(created, true) == created, "show is idempotent");

    // Ground argument: the client prop value unless the model's base lies well
    // below its origin; never a floor below the object's own base.
    require(drop_shadow_ground(248.0f, 247.0f) == kDropShadowEngineGround, "base-origin prop");
    require(drop_shadow_ground(248.0f, 232.0f) == kDropShadowEngineGround,
            "posed-bounds padding stays engine");
    require(drop_shadow_ground(300.0f, 248.0f) == 248.0f, "center-origin model anchors at base");
    require(drop_shadow_ground(248.0f, 260.0f) == kDropShadowEngineGround, "base above origin");
    require(drop_shadow_ground(1000.0f, 248.0f) == kDropShadowEngineGround, "implausible depth");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    require(drop_shadow_ground(248.0f, nan) == kDropShadowEngineGround, "NaN base");
    require(drop_shadow_ground(nan, 248.0f) == kDropShadowEngineGround, "NaN origin");
    require(drop_shadow_ground(248.0f, -std::numeric_limits<float>::infinity()) ==
                kDropShadowEngineGround,
            "infinite base");

    // Band: the client refit planes. Live 6891 crate on the street (z 248):
    // [212, 248, 248, 266]; replay hero in a jump (origin 279.19, floor 248):
    // [212, 248, 279.19, 297.19].
    const DropShadowBand crate = drop_shadow_band(248.0f, kDropShadowEngineGround);
    require(crate.fade_low == 212.0f && crate.floor == 248.0f && crate.origin == 248.0f &&
                crate.fade_high == 266.0f,
            "grounded crate planes");
    const DropShadowBand hero = drop_shadow_band(279.19f, 248.0f);
    require(hero.fade_low == 212.0f && hero.floor == 248.0f && hero.fade_high == 279.19f + 18.0f,
            "hero planes from the traced floor");
    // Zero offset: a grounded object's band holds its own base, so its shadow
    // meets it. An object hovering 50 u over the street never reaches it (no
    // detached shadow); its band starts at its own base.
    require(drop_shadow_reaches(crate, 248.0f), "grounded base receives");
    const DropShadowBand hover = drop_shadow_band(297.66f, drop_shadow_ground(297.66f, 297.0f));
    require(!drop_shadow_reaches(hover, 248.0f), "hovering crate leaves the street dark-free");
    require(drop_shadow_reaches(hover, 297.66f), "hovering crate still shades its own height");
    const DropShadowBand tall = drop_shadow_band(300.0f, drop_shadow_ground(300.0f, 248.0f));
    require(drop_shadow_reaches(tall, 248.0f) && tall.floor == 248.0f,
            "center-origin model shades the street at its base");

    // Posed character decal box expansion: lunges and travelling clips widen
    // box1 XY without altering Z planes, shrinking, or accepting bad inputs.
    {
        float mins[3]{-40.0f, -40.0f, 212.0f};
        float maxs[3]{40.0f, 40.0f, 266.0f};
        const float inside_lo[3]{-10.0f, -10.0f, 248.0f};
        const float inside_hi[3]{10.0f, 10.0f, 320.0f};
        require(!expand_drop_shadow_box(mins, maxs, inside_lo, inside_hi),
                "posed bounds already inside box1 leave it unchanged");
        const float lunge_lo[3]{-20.0f, -15.0f, 248.0f};
        const float lunge_hi[3]{95.0f, 25.0f, 328.0f};  // height 80 -> margin 20
        require(expand_drop_shadow_box(mins, maxs, lunge_lo, lunge_hi),
                "forward lunge expands box1 XY");
        require(mins[0] == -40.0f && maxs[0] == 115.0f && mins[1] == -40.0f && maxs[1] == 45.0f,
                "box1 XY widens to posed bounds plus height margin without shrinking");
        require(mins[2] == 212.0f && maxs[2] == 266.0f,
                "box1 Z receiver band stays untouched");
        const float huge_hi[3]{5000.0f, 25.0f, 328.0f};
        require(!expand_drop_shadow_box(mins, maxs, lunge_lo, huge_hi) && maxs[0] == 115.0f,
                "implausible span rejected without mutating box1");
        const float nan_lo[3]{nan, 0.0f, 248.0f};
        require(!expand_drop_shadow_box(mins, maxs, nan_lo, lunge_hi),
                "NaN posed bounds rejected");
    }

    // Aperture: point lights have none; ortho is square; barn is a rectangle
    // from radius*sin(outer) x radius*sin(inner), long side at full shadow res.
    for (std::uint32_t wire : {kWireOmni, kWireSpot}) {
        const auto none = light_aperture(wire, 640, 22, 42);
        require(none.width == 0 && none.height == 0 && none.shadow_width == 1024 &&
                    none.shadow_height == 1024,
                "non-rect lights keep a zero aperture and the default shadow size");
    }
    {
        // Directional: the widest square ortho beam, whatever its cones.
        const auto sun = light_aperture(kWireDirectional, 640, 22, 42);
        require(sun.width == kLightApertureMax && sun.height == kLightApertureMax &&
                    sun.shadow_width == 1024 && sun.shadow_height == 1024,
                "directional is the widest square beam at full shadow size");
    }
    const auto ortho = light_aperture(kWireOrtho, 640, 22, 42);
    close_to(ortho.width, 640 * std::sin(42 * 3.14159265358979323846 / 180.0), "ortho width", 1e-3);
    require(ortho.width == ortho.height && ortho.shadow_width == 1024 && ortho.shadow_height == 1024,
            "ortho is square");
    const auto barn = light_aperture(kWireBarn, 640, 22, 42);
    close_to(barn.width, 640 * std::sin(42 * 3.14159265358979323846 / 180.0), "barn width", 1e-3);
    close_to(barn.height, 640 * std::sin(22 * 3.14159265358979323846 / 180.0), "barn height", 1e-3);
    require(barn.shadow_width == 1024 && barn.shadow_height > kLightShadowResolutionMin &&
                barn.shadow_height < 1024,
            "barn shadow keeps the aperture aspect");
    const auto tiny = light_aperture(kWireBarn, 16, 0, 1);
    require(tiny.width == kLightApertureMin && tiny.height == kLightApertureMin &&
                tiny.shadow_width == 1024 && tiny.shadow_height == 1024,
            "aperture is clamped to the minimum");
    const auto huge = light_aperture(kWireOrtho, 16384, 0, 89.5f);
    require(huge.width == kLightApertureMax, "aperture is clamped to the maximum");
    {
        auto row = light_row(60, kWireBarn);
        row.radius = 640;
        row.inner_cone = 22;
        row.outer_cone = 42;
        unsigned char desc[kLightDescBytes]{};
        require(build_light_desc(decoded_item(row), desc), "barn desc builds");
        float size[2]{};
        std::memcpy(size, desc + kLightDescOrthoWidth, sizeof(size));
        close_to(size[0], barn.width, "barn desc width", 1e-3);
        close_to(size[1], barn.height, "barn desc height", 1e-3);
        std::int32_t res[2]{};
        std::memcpy(res, desc + kLightDescShadowWidth, sizeof(res));
        require(res[0] == barn.shadow_width && res[1] == barn.shadow_height,
                "barn desc shadow size keeps the aspect");
    }

    // Lights: every type requests a dynamic shadow map at the engine default size.
    for (std::uint32_t wire : {kWireOmni, kWireSpot, kWireDirectional, kWireOrtho, kWireBarn}) {
        auto row = light_row(40 + wire, wire);
        unsigned char desc[kLightDescBytes]{};
        require(build_light_desc(decoded_item(row), desc), "shadow desc builds");
        require(desc[0x3D] == 1, "cast shadows byte set");
        require(desc[kLightDescShadowChannel] == kLightShadowChannelDynamic,
                "dynamic shadow channel (0xFF), never a baked channel");
        std::int32_t width = 0, height = 0;
        std::memcpy(&width, desc + kLightDescShadowWidth, 4);
        std::memcpy(&height, desc + kLightDescShadowHeight, 4);
        const auto expected = light_aperture(wire, row.radius, row.inner_cone, row.outer_cone);
        require(width == expected.shadow_width && height == expected.shadow_height,
                "shadow map size matches the engine default or the aperture aspect");
        require(std::max(width, height) == 1024, "long shadow side is the engine default");

        row.flags &= ~kRowShadows;
        require(build_light_desc(decoded_item(row), desc), "no-shadow desc builds");
        require(desc[0x3D] == 0, "shadows off clears +0x3D");
        require(desc[kLightDescShadowChannel] == 0xFF, "channel stays dynamic");

        // A hidden light keeps the dynamic channel and releases its shadow map.
        row.flags = (row.flags | kRowShadows) & ~kRowVisible;
        require(build_light_desc(decoded_item(row), desc), "hidden desc builds");
        require(desc[0x3D] == 0, "hidden light casts no shadow");
        require(desc[kLightDescShadowChannel] == 0xFF, "hidden light is not a baked channel");
        require(desc[0x78] == 0 && desc[0x79] == 0 && desc[0x7A] == 0,
                "hidden light contributes nothing");
        // Ortho/barn ignore the +0x78 enables, so a hidden light must also emit no color.
        float hidden_color[6]{};
        std::memcpy(hidden_color, desc + 0x04, sizeof(hidden_color));
        for (float channel : hidden_color)
            require(channel == 0.0f, "hidden light emits no color");
    }

    // Toggling shadows on a spawned light is a live update, not a re-create.
    Config desired{};
    SceneSandboxWireRow rows[2] = {light_row(1, kWireSpot),
                                   prop_row(2, "models/props_street/crate.vmdl_c")};
    desired.items[0] = decoded_item(rows[0]);
    desired.items[1] = decoded_item(rows[1]);
    desired.count = 2;
    LiveItem live[2] = {applied(desired.items[0]), applied(desired.items[1])};
    desired.items[0].flags &= ~kRowShadows;
    Plan plan = reconcile(desired, live, 2, 7, 7);
    require(plan.create_count == 0 && plan.delete_count == 0, "light shadow toggle keeps object");
    require(plan.light_count == 1 && plan.lights[0] == 1, "light shadow toggle rewrites desc");
    live[0] = applied(desired.items[0]);
    // A prop shadow toggle is a flag sync on the same object.
    desired.items[1].flags &= ~kRowShadows;
    plan = reconcile(desired, live, 2, 7, 7);
    require(plan.create_count == 0 && plan.delete_count == 0 && plan.transform_count == 0,
            "prop shadow toggle keeps object");
    require(plan.flags_count == 1 && plan.flags[0] == 2, "prop shadow toggle syncs flags");
}

float desc_f32(const unsigned char* desc, std::size_t offset) {
    float value = 0;
    std::memcpy(&value, desc + offset, sizeof(value));
    return value;
}

void test_barn_lights() {
    // The omni2 generator port matches the client function field by field.
    for (const auto& reference : kBarnReference) {
        unsigned char descs[kMaxBarnFrusta][kBarnDescBytes]{};
        const auto count = generate_omni2_descs(reference.color, reference.cast, reference.range,
                                                reference.outer, reference.inner,
                                                reference.skirt, descs);
        require(count == reference.count, "omni2 frustum count matches the client");
        for (std::uint32_t face = 0; face < count; ++face) {
            for (std::size_t field = 0; field < 59; ++field) {
                float expected = 0;
                std::memcpy(&expected, &reference.bits[face][field], sizeof(expected));
                if (std::isnan(expected)) {
                    std::uint32_t bits = 0;
                    std::memcpy(&bits, descs[face] + field * 4, 4);
                    require(bits == reference.bits[face][field], "omni2 integer field matches");
                    continue;
                }
                const float actual = desc_f32(descs[face], field * 4);
                const double tolerance = 2e-4 * std::max(1.0, double(std::abs(expected)));
                require(std::abs(double(actual) - double(expected)) <= tolerance,
                        "omni2 desc field matches the client generator");
            }
            require(descs[face][0xEC] == reference.tail[face][0] &&
                        descs[face][kBarnDescFlags] == reference.tail[face][1],
                    "omni2 flag bytes match");
            for (std::size_t offset = 0xEE; offset < kBarnDescBytes; ++offset)
                require(descs[face][offset] == 0, "luminaire tail stays zero");
        }
    }

    // Frustum count rules: <= 45 degrees one face, <= 135 five, else six.
    const float white[3] = {1, 1, 1};
    unsigned char descs[kMaxBarnFrusta][kBarnDescBytes]{};
    require(generate_omni2_descs(white, true, 512, 45, 10, kBarnSkirt, descs) == 1, "45 deg spot");
    require(generate_omni2_descs(white, true, 512, 46, 10, kBarnSkirt, descs) == 5, "46 deg spot");
    require(generate_omni2_descs(white, true, 512, 89.5f, 10, kBarnSkirt, descs) == 5,
            "widest spot");
    require(generate_omni2_descs(white, true, 512, 180, 180, kBarnSkirt, descs) == 6, "omni");
    require(generate_omni2_descs(white, false, 512, 180, 180, kBarnSkirt, descs) == 1,
            "unshadowed omni is one box");
    require(descs[0][kBarnDescFlags] == 3, "box desc flag");
    require(generate_omni2_descs(white, true, 1, 30, 10, kBarnSkirt, descs) == 0,
            "range inside the near plane is rejected");
    require(generate_omni2_descs(white, true, 512, 30, 10, 1.0f, descs) == 0,
            "skirt of 1 is rejected");

    // Light type routing.
    require(uses_barn_light(kWireOmni) && uses_barn_light(kWireSpot) &&
                uses_barn_light(kWireBarn) && !uses_barn_light(kWireDirectional) &&
                !uses_barn_light(kWireOrtho),
            "spot, omni and barn are barn lights");

    // Item -> barn light: color, shadow attribute, layout and unscaled matrix.
    auto omni_row = light_row(70, kWireOmni);
    omni_row.scale = 3;
    omni_row.angles[0] = 20;
    omni_row.angles[1] = 35;
    Item omni = decoded_item(omni_row);
    BarnLight light{};
    require(build_barn_light(omni, light), "omni barn light builds");
    require(light.count == 6 && light.cast_shadows, "shadowed omni is six frusta");
    for (int axis = 0; axis < 3; ++axis)
        close_to(desc_f32(light.descs[0].data(), kBarnDescColor + std::size_t(axis) * 4),
                 static_cast<double>(srgb_to_linear(omni.color[axis])) *
                     static_cast<double>(omni.intensity) * static_cast<double>(kBarnIntensityScale),
                 "omni color", 1e-2);
    Item unit = omni;
    unit.scale = 1;
    Transform transform{};
    require(build_transform(unit, transform), "unit transform");
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 4; ++column)
            close_to(light.matrix[row][column], transform.matrix[row][column],
                     "barn matrix is the unscaled light transform");
    for (int row = 0; row < 3; ++row)
        close_to(light.matrix[row][0], transform.forward[row], "local +X is the light forward");

    Item hidden = omni;
    hidden.flags &= ~kRowVisible;
    BarnLight dark{};
    require(build_barn_light(hidden, dark), "hidden omni builds");
    require(dark.count == 6 && !dark.cast_shadows, "hide keeps the layout, drops the shadow");
    for (std::uint32_t face = 0; face < dark.count; ++face)
        for (int axis = 0; axis < 3; ++axis)
            require(desc_f32(dark.descs[face].data(), kBarnDescColor + std::size_t(axis) * 4) ==
                        0.0f,
                    "hidden barn light emits nothing");
    Item unshadowed = omni;
    unshadowed.flags &= ~kRowShadows;
    require(build_barn_light(unshadowed, dark) && dark.count == 1 && !dark.cast_shadows,
            "unshadowed omni is one box");

    Item spot = decoded_item(light_row(71, kWireSpot));
    require(build_barn_light(spot, light), "spot barn light builds");
    require(light.count == 5, "50 degree shadowed spot is five frusta");
    const double pi = 3.14159265358979323846;
    const double cos_outer = std::cos(50 * pi / 180), cos_inner = std::cos(20 * pi / 180);
    close_to(desc_f32(light.descs[0].data(), 0xE0), cos_outer / (cos_outer - cos_inner),
             "spot cone falloff", 1e-3);

    Item barn = decoded_item(light_row(72, kWireBarn));
    require(build_barn_light(barn, light), "barn light builds");
    require(light.count == 1 && light.cast_shadows, "barn is one projector");
    close_to(desc_f32(light.descs[0].data(), 0x04), -1.0 / std::tan(50 * pi / 180),
             "barn width from outer", 1e-4);
    close_to(desc_f32(light.descs[0].data(), 0x18), 1.0 / std::tan(20 * pi / 180),
             "barn height from inner", 1e-4);
    close_to(desc_f32(light.descs[0].data(), 0xE0), 1.0, "barn has no radial cone");
    close_to(desc_f32(light.descs[0].data(), 0xE4), 0.0, "barn has no radial cone");
    close_to(desc_f32(light.descs[0].data(), 0x80), 1.0, "barn near plane faces +X");
    close_to(desc_f32(light.descs[0].data(), 0x8C), kBarnNear, "barn near plane distance");
    require(!build_barn_light(decoded_item(light_row(73, kWireDirectional)), light),
            "directional stays a CreateLightObject light");
    Item broken = spot;
    broken.intensity = std::numeric_limits<float>::quiet_NaN();
    require(!build_barn_light(broken, light), "non-finite rows are rejected");

    // Attribute table: insert, update, full and overflow cases never allocate.
    unsigned char table[0x70]{};
    require(set_inline_int_attribute(table, kBarnAttrCastShadows, 0), "insert attribute");
    std::uint32_t key = 0;
    std::int32_t value = -1;
    std::memcpy(&key, table, 4);
    std::memcpy(&value, table + kAttributeValues, 4);
    require(key == kBarnAttrCastShadows && value == 0, "key and value written");
    require(set_inline_int_attribute(table, kBarnAttrFrustumCount, 6), "second attribute");
    require(set_inline_int_attribute(table, kBarnAttrCastShadows, 1), "update attribute");
    std::memcpy(&value, table + kAttributeValues, 4);
    require(value == 1, "update rewrites the same slot");
    std::memcpy(&key, table + 8, 4);
    require(key == 0, "update adds no slot");
    require(!set_inline_int_attribute(table, 0, 1), "zero key rejected");
    unsigned char full[0x70]{};
    for (std::uint32_t slot = 0; slot < kAttributeInlineSlots; ++slot) {
        const std::uint32_t other = 100 + slot;
        std::memcpy(full + slot * 4, &other, 4);
    }
    require(!set_inline_int_attribute(full, kBarnAttrCastShadows, 1), "full table refused");
    require(set_inline_int_attribute(full, 105, 9), "existing key in a full table updates");
    unsigned char spilled[0x70]{};
    const std::uint64_t node = 0x1000;
    std::memcpy(spilled + kAttributeOverflow, &node, sizeof(node));
    require(!set_inline_int_attribute(spilled, kBarnAttrCastShadows, 1),
            "a block with overflow nodes is never extended");

    // Desc copy keeps the destination's engine-owned +0xED bits.
    unsigned char source[kBarnDescBytes]{}, destination[kBarnDescBytes]{};
    std::memset(source, 0x11, sizeof(source));
    source[kBarnDescFlags] = 0x02;
    destination[kBarnDescFlags] = 0xF1;
    destination[0xEE] = 0x77;
    copy_barn_desc(destination, source);
    require(destination[kBarnDescFlags] == 0xF2, "low flag bits from the source");
    require(destination[0xEE] == 0x77, "padding is not copied");
    require(destination[0] == 0x11 && destination[kBarnDescBytes - 1] == 0x11,
            "desc payload copied");

    // Type flags: no fog, no bounce, not baked; everything else untouched.
    constexpr std::uint64_t engine =
        0x2000000000000000ULL | kBarnTypeBounce | kBarnTypeBakedDirect | 0x5;
    static_assert(barn_type_flags(engine) == (0x2000000000000000ULL | kBarnTypeNoFog | 0x5),
                  "barn type flags");
}

// Light softness: 0 keeps every descriptor bit of the legacy hard light; a
// soft light widens the range fade, grows the luminaire, feathers barn doors,
// narrows a spot's inner cone and widens a parallel light's falloff.
bool same_barn(const BarnLight& a, const BarnLight& b) {
    if (a.count != b.count || a.cast_shadows != b.cast_shadows ||
        std::memcmp(a.matrix, b.matrix, sizeof(a.matrix)) != 0)
        return false;
    for (std::uint32_t face = 0; face < a.count; ++face)
        if (std::memcmp(a.descs[face].data(), b.descs[face].data(), kBarnDescBytes) != 0)
            return false;
    return true;
}
bool finite_desc(const unsigned char* desc, std::size_t bytes) {
    for (std::size_t offset = 0; offset + 4 <= bytes; offset += 4) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, desc + offset, 4);
        // A float field is NaN/Inf only when its exponent is all ones; the
        // integer fields here (cookie -1, flags, kBarnSoftHard) never are,
        // except the cookie's 0xFFFFFFFF which is checked by offset below.
        if ((bits & 0x7F800000u) == 0x7F800000u && bits != 0xFFFFFFFFu)
            return false;
    }
    return true;
}

void test_light_softness() {
    // Pure mappings.
    require(clamp_softness(-1.0f) == 0.0f && clamp_softness(2.0f) == 1.0f &&
                clamp_softness(std::numeric_limits<float>::quiet_NaN()) == 0.0f,
            "softness clamps to 0..1 and NaN reads as 0");
    require(barn_skirt(0.0f) == kBarnSkirt, "softness 0 keeps the 10 % skirt");
    close_to(barn_skirt(1.0f), 0.90, "full softness feathers 90 % of the range");
    close_to(barn_skirt(0.5f), 0.10 + 0.5 * 0.80, "half softness skirt");
    require(luminaire_size(0.0f, 640.0f) == 0.0f, "softness 0 has no luminaire");
    close_to(luminaire_size(1.0f, 100.0f), 12.0, "small range: 12 % of the range");
    close_to(luminaire_size(0.5f, 4000.0f), 16.0, "large range: capped at 32 u");
    require(barn_edge_softness(1.0f) == kSoftBarnEdgeMin, "full softness edge floor");
    close_to(barn_edge_softness(0.25f), 0.75, "barn edge is 1 - softness");
    require(spot_soft_inner(20.0f, 0.0f) == 20.0f, "softness 0 keeps the inner cone");
    require(spot_soft_inner(20.0f, 1.0f) == 0.0f, "full softness blends from the centre");
    close_to(spot_soft_inner(20.0f, 0.5f), 10.0, "half softness halves the inner cone");
    require(directional_falloff(0.0f) == 1.0f, "softness 0 falloff");
    close_to(directional_falloff(1.0f), 3.0, "full softness falloff");

    // Softness 0 is bit-identical to the legacy generator calls.
    const float white[3] = {1, 1, 1};
    unsigned char legacy[kMaxBarnFrusta][kBarnDescBytes]{};
    unsigned char zero[kMaxBarnFrusta][kBarnDescBytes]{};
    require(generate_omni2_descs(white, true, 512, 40, 12, kBarnSkirt, legacy) == 1 &&
                generate_omni2_descs(white, true, 512, 40, 12, kBarnSkirt, zero, 0.0f) == 1 &&
                std::memcmp(legacy, zero, sizeof(legacy)) == 0,
            "size_y 0 is the legacy omni2 output");
    unsigned char legacy_barn[kBarnDescBytes]{}, zero_barn[kBarnDescBytes]{};
    require(generate_barn_projector_desc(white, 512, 40, 20, kBarnSkirt, legacy_barn) &&
                generate_barn_projector_desc(white, 512, 40, 20, kBarnSkirt, zero_barn, 0.0f) &&
                std::memcmp(legacy_barn, zero_barn, sizeof(legacy_barn)) == 0,
            "softness 0 is the legacy barn projector");
    std::uint32_t hard = 0;
    std::memcpy(&hard, legacy_barn + 0xA0, 4);
    require(hard == 0x3F7FFFFEu, "hard barn doors keep 0x3F7FFFFE");
    // A luminaire widens a tight shadowed spot to a hemisphere: the single
    // 42-degree frustum becomes five finite faces (client 0x22DEA2D).
    {
        unsigned char tight[kMaxBarnFrusta][kBarnDescBytes]{};
        unsigned char tight_zero[kMaxBarnFrusta][kBarnDescBytes]{};
        unsigned char soft_spot[kMaxBarnFrusta][kBarnDescBytes]{};
        require(generate_omni2_descs(white, true, 640, 42, 20, kBarnSkirt, tight) == 1 &&
                    generate_omni2_descs(white, true, 640, 42, 20, kBarnSkirt, tight_zero,
                                         0.0f) == 1 &&
                    std::memcmp(tight, tight_zero, sizeof(tight)) == 0,
                "a hard 42-degree shadowed spot keeps one legacy frustum");
        require(generate_omni2_descs(white, true, 640, 42, 0, kBarnSkirt, soft_spot, 8.0f) == 5,
                "a luminaire widens a 42-degree spot to five frusta");
        for (std::uint32_t face = 0; face < 5; ++face)
            require(finite_desc(soft_spot[face], 0xC4) &&
                        finite_desc(soft_spot[face] + 0xC8, 0x24),
                    "widened spot frusta are finite");
        require(std::memcmp(soft_spot[0], tight[0], 0xA0) != 0,
                "the widened front face is not the tight 42-degree frustum");
        unsigned char no_shadow[kMaxBarnFrusta][kBarnDescBytes]{};
        require(generate_omni2_descs(white, false, 640, 42, 0, kBarnSkirt, no_shadow, 8.0f) == 1,
                "an unshadowed soft spot keeps its single box");
        // Narrow shadowed soft spots at minimum range: reach can be <= kBarnNear (1.0),
        // including the exact 1.0 boundary, and must still build five finite frusta.
        for (const float outer : {1.0f, 2.0f, 3.583f, 4.0f}) {
            for (const float softness : {0.01f, 0.382f, 0.5f, 1.0f}) {
                const float size = luminaire_size(softness, kRadiusMin);
                unsigned char narrow[kMaxBarnFrusta][kBarnDescBytes]{};
                require(generate_omni2_descs(white, true, kRadiusMin, outer, 0.0f,
                                             barn_skirt(softness), narrow, size) == 5,
                        "narrow soft spot at min range builds five frusta");
                for (std::uint32_t face = 0; face < 5; ++face)
                    require(finite_desc(narrow[face], 0xC4) &&
                                finite_desc(narrow[face] + 0xC8, 0x24),
                            "narrow soft spot frusta stay finite");
            }
        }
    }
    require(generate_omni2_descs(white, true, 512, 40, 12, kBarnSkirt, zero, 600.0f) == 0 &&
                generate_omni2_descs(white, true, 512, 40, 12, kBarnSkirt, zero, -1.0f) == 0 &&
                !generate_barn_projector_desc(white, 512, 40, 20, kBarnSkirt, zero_barn, 1.5f),
            "an out-of-range luminaire or softness is rejected");

    for (std::uint32_t type : {kWireOmni, kWireSpot, kWireBarn}) {
        Item hard_item = decoded_item(light_row(80 + type, type));
        Item zero_item = hard_item;
        zero_item.softness = 0.0f;
        BarnLight a{}, b{};
        require(build_barn_light(hard_item, a) && build_barn_light(zero_item, b) &&
                    same_barn(a, b),
                "softness 0 builds the legacy barn light");
        auto soft_row = light_row(90 + type, type);
        soft_row.softness = 0.6f;
        Item soft = decoded_item(soft_row);
        require(soft.softness == 0.6f, "decode keeps a light's softness");
        BarnLight c{};
        require(build_barn_light(soft, c) && c.count == a.count, "soft barn light builds");
        for (std::uint32_t face = 0; face < c.count; ++face)
            require(finite_desc(c.descs[face].data(), 0xC4) &&
                        finite_desc(c.descs[face].data() + 0xC8, 0x24),
                    "soft barn light has no NaN or Inf");
        // Range fade: skirt 0.1 + 0.6 * 0.8 = 0.58 -> fade start 0.42 * range.
        const float range = hard_item.radius;
        const float start = (1.0f - barn_skirt(0.6f)) * range;
        close_to(desc_f32(c.descs[0].data(), 0xCC), 1.0 / double(start - range),
                 "softness widens the range fade skirt", 1e-6);
        require(desc_f32(c.descs[0].data(), 0xCC) != desc_f32(a.descs[0].data(), 0xCC),
                "the soft range fade differs from the hard one");
        if (type == kWireBarn) {
            close_to(desc_f32(c.descs[0].data(), 0xA0), 0.4, "barn doors feather (X)");
            close_to(desc_f32(c.descs[0].data(), 0xA4), 0.4, "barn doors feather (Y)");
            close_to(desc_f32(c.descs[0].data(), 0xE8), 0.0, "barn has no luminaire radius");
        } else {
            std::uint32_t edge = 0;
            std::memcpy(&edge, c.descs[0].data() + 0xA0, 4);
            require(edge == 0x3F7FFFFEu, "spot and omni keep hard edge bits");
            close_to(desc_f32(c.descs[0].data(), 0xE8),
                     0.6 * std::min(double(range) * 0.12, 32.0),
                     "spot / omni luminaire radius at +0xE8");
        }
        if (type == kWireSpot) {
            const double pi = 3.14159265358979323846;
            const double outer = std::cos(50 * pi / 180);
            const double inner = std::cos(20 * (1 - 0.6 * 1.0) * pi / 180);
            close_to(desc_f32(c.descs[0].data(), 0xE0), outer / (outer - inner),
                     "spot blend narrows the inner cone", 1e-3);
        }
    }
    // Directional / ortho: the CLightObjectDesc falloff at +0x20.
    for (std::uint32_t type : {kWireDirectional, kWireOrtho}) {
        auto row = light_row(100 + type, type);
        unsigned char hard_desc[kLightDescBytes]{}, soft_desc[kLightDescBytes]{};
        require(build_light_desc(decoded_item(row), hard_desc), "hard parallel desc builds");
        require(desc_f32(hard_desc, 0x20) == 1.0f, "softness 0 falloff is 1");
        row.softness = 0.5f;
        require(build_light_desc(decoded_item(row), soft_desc), "soft parallel desc builds");
        close_to(desc_f32(soft_desc, 0x20), 2.0, "softness widens the parallel falloff");
        require(std::memcmp(hard_desc, soft_desc, 0x20) == 0 &&
                    std::memcmp(hard_desc + 0x24, soft_desc + 0x24, kLightDescBytes - 0x24) == 0,
                "softness changes only the parallel falloff");
    }
    // Decode: an out-of-range or non-finite softness rejects the row; a prop
    // row's softness is ignored.
    auto bad = light_row(110, kWireSpot);
    bad.softness = 1.5f;
    Item out{};
    require(!decode_row(bad, out), "softness above 1 is rejected");
    bad.softness = std::numeric_limits<float>::quiet_NaN();
    require(!decode_row(bad, out), "non-finite softness is rejected");
    auto prop = prop_row(111, "models/props/crate.vmdl_c");
    prop.softness = 0.5f;
    require(decode_row(prop, out) && out.softness == 0.0f, "a prop carries no softness");
    // Reconcile: a softness change is a light update.
    Config desired{};
    desired.active = true;
    desired.count = 1;
    desired.items[0] = decoded_item(light_row(120, kWireSpot));
    LiveItem live = applied(desired.items[0]);
    require(reconcile(desired, &live, 1, 1, 1).empty(), "same light, no update");
    desired.items[0].softness = 0.3f;
    const Plan plan = reconcile(desired, &live, 1, 1, 1);
    require(plan.light_count == 1 && plan.lights[0] == 120 && plan.transform_count == 0 &&
                plan.create_count == 0,
            "a softness change updates the light in place");
    live = applied(desired.items[0]);
    require(reconcile(desired, &live, 1, 1, 1).empty(), "applied softness settles");
}

void test_kelvin() {
    // Python's kelvin_to_rgb rounds these exact values to 4 decimals.
    double rgb[3];
    kelvin_to_rgb(2000.0, rgb);
    close_to(rgb[0], 1.0, "2000 K red", 1e-9);
    close_to(rgb[1], 0.5367, "2000 K green", 5e-5);
    close_to(rgb[2], 0.0545, "2000 K blue", 5e-5);
    kelvin_to_rgb(5600.0, rgb);
    close_to(rgb[0], 1.0, "5600 K red", 1e-9);
    close_to(rgb[1], 0.9384, "5600 K green", 5e-5);
    close_to(rgb[2], 0.8835, "5600 K blue", 5e-5);
    kelvin_to_rgb(10000.0, rgb);
    close_to(rgb[0], 0.791, "10000 K red", 5e-5);
    close_to(rgb[1], 0.8552, "10000 K green", 5e-5);
    close_to(rgb[2], 1.0, "10000 K blue", 1e-9);
    // Clamped at both ends, and a non-finite temperature reads as daylight.
    double low[3], high[3], nan_rgb[3], day[3];
    kelvin_to_rgb(500.0, low);
    kelvin_to_rgb(2000.0, rgb);
    require(std::equal(low, low + 3, rgb), "below 2000 K clamps");
    kelvin_to_rgb(40000.0, high);
    kelvin_to_rgb(10000.0, rgb);
    require(std::equal(high, high + 3, rgb), "above 10000 K clamps");
    kelvin_to_rgb(std::numeric_limits<double>::quiet_NaN(), nan_rgb);
    kelvin_to_rgb(kKelvinDefault, day);
    require(std::equal(nan_rgb, nan_rgb + 3, day), "NaN kelvin reads as the default");
    // Round trip and monotonic: warmer is redder, cooler is bluer.
    double previous[3]{};
    for (double kelvin = 2000.0; kelvin <= 10000.0; kelvin += 100.0) {
        kelvin_to_rgb(kelvin, rgb);
        close_to(rgb_to_kelvin(rgb), kelvin, "kelvin round trip", 0.5);
        for (int channel = 0; channel < 3; ++channel)
            require(rgb[channel] >= 0.0 && rgb[channel] <= 1.0, "kelvin rgb in 0..1");
        if (kelvin > 2000.0) {
            require(rgb[0] <= previous[0] + 1e-12, "red never rises with kelvin");
            require(rgb[2] >= previous[2] - 1e-12, "blue never falls with kelvin");
        }
        std::copy(rgb, rgb + 3, previous);
    }
    double warm[3], cool[3];
    kelvin_to_rgb(2800.0, warm);
    kelvin_to_rgb(7500.0, cool);
    require(warm[0] > cool[0] && cool[2] > warm[2], "warm is red, cool is blue");
    const double black[3] = {0, 0, 0}, blue[3] = {0, 0, 1},
                 bad[3] = {std::numeric_limits<double>::quiet_NaN(), 1, 1};
    close_to(rgb_to_kelvin(black), kKelvinMin, "black is the warm end", 1e-6);
    close_to(rgb_to_kelvin(blue), kKelvinMax, "pure blue is the cool end", 1e-6);
    require(std::isfinite(rgb_to_kelvin(bad)), "a NaN channel stays finite");
    close_to(srgb_to_linear(0.0f), 0.0, "srgb 0 stays 0", 1e-6);
    close_to(srgb_to_linear(1.0f), 1.0, "srgb 1 stays 1", 1e-6);
    close_to(srgb_to_linear(0.5f), 0.214041, "srgb 0.5 converts to linear", 1e-4);
    require(srgb_to_linear(0.25f) < 0.06f, "mid-low srgb stays deep in linear space");
}

// Cast shadows audit: every light type follows kRowShadows through its own
// engine path, a hidden light drops its maps, and a toggle always reaches the
// runtime as a light rewrite (never a flags-only sync that skips the desc).
void test_light_cast_shadows_all_types() {
    struct Case {
        std::uint32_t wire;
        float outer;
        std::uint32_t maps;
    };
    const Case cases[] = {{kWireOmni, 50, 6},        {kWireSpot, 30, 1},
                          {kWireSpot, 50, 5},        {kWireBarn, 50, 1},
                          {kWireDirectional, 50, 1}, {kWireOrtho, 50, 1}};
    for (const Case& test : cases) {
        auto row = light_row(90 + test.wire, test.wire);
        row.outer_cone = test.outer;
        row.inner_cone = std::min(row.inner_cone, test.outer);
        const Item on = decoded_item(row);
        Item off = on;
        off.flags &= ~kRowShadows;
        Item hidden = on;
        hidden.flags &= ~kRowVisible;
        require(light_shadow_maps(on) == test.maps, "cast shadows on asks for its shadow maps");
        require(light_shadow_maps(off) == 0, "cast shadows off asks for no shadow map");
        require(light_shadow_maps(hidden) == 0, "a hidden light frees its shadow maps");
        require(light_shadow_hint(test.wire) && *light_shadow_hint(test.wire),
                "every light type explains its shadows");
        if (uses_barn_light(test.wire)) {
            BarnLight shadowed{}, plain{};
            require(build_barn_light(on, shadowed) && build_barn_light(off, plain),
                    "barn path builds both shadow states");
            require(shadowed.cast_shadows && !plain.cast_shadows,
                    "the castshadows attribute follows the row");
            if (test.wire == kWireBarn)
                require(shadowed.count == 1 && plain.count == 1 &&
                            std::memcmp(shadowed.descs[0].data(), plain.descs[0].data(),
                                        kBarnDescBytes) == 0,
                        "a barn toggles shadows in place through its attribute alone");
            else
                require(plain.count == 1 && plain.descs[0][kBarnDescFlags] == 3,
                        "an unshadowed spot or omni is one lit box");
        } else {
            alignas(16) unsigned char shadowed[kLightDescBytes]{}, plain[kLightDescBytes]{};
            require(build_light_desc(on, shadowed) && build_light_desc(off, plain),
                    "light object path builds both shadow states");
            require(shadowed[0x3D] == 1 && plain[0x3D] == 0,
                    "the CLightObjectDesc +0x3D cast byte follows the row");
            require(shadowed[0x74] == 0xFF && plain[0x74] == 0xFF,
                    "both states stay on the dynamic shadow channel");
        }
        // Reconcile: the toggle (either direction) is one in-place light update.
        for (int direction = 0; direction < 2; ++direction) {
            Config desired{};
            desired.count = 1;
            desired.items[0] = direction ? on : off;
            LiveItem live = applied(direction ? off : on);
            const Plan plan = reconcile(desired, &live, 1, 3, 3);
            require(plan.light_count == 1 && plan.lights[0] == on.uid &&
                        plan.create_count == 0 && plan.delete_count == 0 &&
                        plan.flags_count == 0,
                    "a Cast shadows toggle is one light rewrite");
        }
    }
    Item prop = decoded_item(prop_row(99, "models/props_street/crate.vmdl_c"));
    require(light_shadow_maps(prop) == 0, "props are not shadow-map lights");
}

// The Scene list's shadow budget: every placed light's maps summed, broken
// down by type; hidden / unshadowed lights and props add nothing.
void test_scene_shadow_budget() {
    auto light = [](std::uint32_t uid, std::uint32_t wire, float outer) {
        auto row = light_row(uid, wire);
        row.outer_cone = outer;
        row.inner_cone = std::min(row.inner_cone, outer);
        return decoded_item(row);
    };
    Item items[8];
    items[0] = light(1, kWireOmni, 50);         // 6
    items[1] = light(2, kWireSpot, 30);         // 1
    items[2] = light(3, kWireSpot, 50);         // 5
    items[3] = light(4, kWireBarn, 50);         // 1
    items[4] = light(5, kWireDirectional, 50);  // 1
    items[5] = light(6, kWireOrtho, 50);        // 1
    items[6] = light(7, kWireOmni, 50);
    items[6].flags &= ~kRowShadows;             // 0
    items[7] = decoded_item(prop_row(99, "models/props_street/crate.vmdl_c"));
    const ShadowBudget budget = scene_shadow_budget(items, 8);
    require(budget.total == 15 && scene_shadow_maps(items, 8) == 15,
            "the scene sums every light's shadow maps");
    require(budget.omni == 6 && budget.spot == 6 && budget.barn == 1 && budget.directional == 2,
            "the shadow budget breaks down by light type");
    require(budget.lights == 7 && budget.shadowed == 6,
            "the budget counts placed and shadowed lights");
    require(scene_shadow_maps(items, 0) == 0 && scene_shadow_maps(nullptr, 4) == 0,
            "an empty scene has no shadow maps");
    require(kShadowBudgetWarm < kShadowBudgetMaps, "the warm threshold sits under the cap");
}

// Trackball rotate (R, R): quaternion composition about the view's up / right.
void test_trackball_rotate() {
    auto same_orientation = [](const double a[3], const double b[3]) {
        const SourceAxes x = source_axes(a[0], a[1], a[2]), y = source_axes(b[0], b[1], b[2]);
        double worst = 0;
        for (int i = 0; i < 3; ++i) {
            worst = std::max(worst, std::abs(x.forward[std::size_t(i)] - y.forward[std::size_t(i)]));
            worst = std::max(worst, std::abs(x.right[std::size_t(i)] - y.right[std::size_t(i)]));
            worst = std::max(worst, std::abs(x.up[std::size_t(i)] - y.up[std::size_t(i)]));
        }
        return worst;
    };
    // Angles survive the quaternion round trip (including the poles).
    const double samples[][3] = {{0, 0, 0},   {10, 20, 30},  {-45, 170, -60},
                                 {89, -30, 5}, {90, 40, 0},  {-90, -120, 0}};
    for (const auto& angles : samples) {
        double back[3]{};
        require(angles_from_quat(quat_from_angles(angles), back),
                "quaternion angles round trip");
        require(same_orientation(angles, back) < 1e-9, "the round trip keeps the orientation");
    }
    // A camera looking down +X: up is +Z, right is -Y.
    const SourceAxes camera = source_axes(0, 0, 0);
    // Zero travel is exactly no change (no drift).
    const double start[3] = {12.5, -33.0, 7.25};
    Quat q = quat_from_angles(start);
    const Quat before = q;
    for (int step = 0; step < 1000; ++step)
        require(trackball_rotate(q, camera.up, camera.right, 0.0, 0.0, kTrackballDegreesPerPixel),
                "a still pointer is a valid trackball step");
    require(q.w == before.w && q.x == before.x && q.y == before.y && q.z == before.z,
            "a still pointer never drifts the orientation");
    // Horizontal travel turns about the view's up: 180 px = 90 degrees of yaw.
    const double level[3] = {0, 0, 0};
    q = quat_from_angles(level);
    require(trackball_rotate(q, camera.up, camera.right, 180.0, 0.0, kTrackballDegreesPerPixel),
            "a horizontal trackball step");
    double turned[3]{};
    require(angles_from_quat(q, turned), "trackball result converts back");
    close_to(turned[1], 90.0, "dragging right yaws about the view's up", 1e-9);
    close_to(turned[0], 0.0, "a horizontal drag keeps the pitch", 1e-9);
    // Many small steps compose to the same result as one big step.
    Quat stepped = quat_from_angles(level);
    for (int step = 0; step < 180; ++step)
        trackball_rotate(stepped, camera.up, camera.right, 1.0, 0.0, kTrackballDegreesPerPixel);
    double stepped_angles[3]{};
    angles_from_quat(stepped, stepped_angles);
    require(same_orientation(turned, stepped_angles) < 1e-9,
            "small trackball steps compose without drift");
    // Vertical travel turns about the view's right through the pole and past
    // it: never NaN, never a gimbal flip of the orientation itself.
    q = quat_from_angles(level);
    double previous[3] = {0, 0, 0};
    for (int step = 0; step < 360; ++step) {
        require(trackball_rotate(q, camera.up, camera.right, 0.0, 1.0, kTrackballDegreesPerPixel),
                "a vertical trackball step");
        double now[3]{};
        require(angles_from_quat(q, now) && std::isfinite(now[0]) && std::isfinite(now[1]) &&
                    std::isfinite(now[2]),
                "a trackball step through the pole stays finite");
        // Each half-degree step moves the orientation by about half a degree.
        require(same_orientation(previous, now) < 0.02,
                "the orientation never jumps at the pole");
        std::copy(now, now + 3, previous);
    }
    // 180 px down from level reaches the pole exactly.
    q = quat_from_angles(level);
    trackball_rotate(q, camera.up, camera.right, 0.0, 180.0, kTrackballDegreesPerPixel);
    double pole[3]{};
    require(angles_from_quat(q, pole), "the pole converts back");
    // The near side swings down, so the far-facing forward tilts up (pitch -90).
    close_to(pole[0], -90.0, "dragging down swings the near side down to the pole", 1e-6);
    // Starting at the pole, a horizontal drag still turns (no gimbal lock).
    const double at_pole[3] = {90, 0, 0};
    q = quat_from_angles(at_pole);
    trackball_rotate(q, camera.up, camera.right, 60.0, 0.0, kTrackballDegreesPerPixel);
    double off_pole[3]{};
    require(angles_from_quat(q, off_pole), "a turn at the pole converts back");
    require(same_orientation(at_pole, off_pole) > 0.2,
            "a horizontal drag at the pole still turns the object");
    // Bad input fails closed.
    Quat untouched = quat_from_angles(start);
    const Quat kept = untouched;
    require(!trackball_rotate(untouched, camera.up, camera.right,
                              std::numeric_limits<double>::quiet_NaN(), 0, 0.5) &&
                !trackball_rotate(untouched, {0, 0, 0}, camera.right, 1, 0, 0.5) &&
                untouched.w == kept.w && untouched.x == kept.x,
            "a bad trackball step leaves the orientation alone");
    double out[3] = {1, 2, 3};
    require(!angles_from_quat(Quat{0, 0, 0, 0}, out) && out[0] == 1,
            "a zero quaternion is rejected");
}

// Left Alt surface snap while moving: the origin lands on the surface hit.
void test_surface_snap() {
    const double base[3] = {100, 200, 300};
    const double hit[3] = {-50, 75, 12};
    double out[3]{};
    require(surface_snap_position(base, hit, -1, out) && out[0] == -50 && out[1] == 75 &&
                out[2] == 12,
            "unlocked surface snap takes the whole surface point");
    require(surface_snap_position(base, hit, 2, out) && out[0] == 100 && out[1] == 200 &&
                out[2] == 12,
            "a Z lock matches the surface height only");
    require(surface_snap_position(base, hit, 0, out) && out[0] == -50 && out[1] == 200 &&
                out[2] == 300,
            "an X lock takes only the surface X");
    require(!surface_snap_position(base, nullptr, -1, out) && out[0] == 100 && out[1] == 200 &&
                out[2] == 300,
            "no surface under the cursor keeps the normal move");
    const double nan_hit[3] = {std::numeric_limits<double>::quiet_NaN(), 0, 0};
    require(!surface_snap_position(base, nan_hit, -1, out) && out[0] == 100,
            "a NaN surface hit never moves the object");
    const double far_hit[3] = {1e9, -1e9, 0};
    require(surface_snap_position(base, far_hit, -1, out) &&
                out[0] == double(kPositionLimit) && out[1] == -double(kPositionLimit),
            "a surface snap stays inside the position limit");
}

// The inspector's Position sliders: a fine track around the published value,
// entry up to the wire limit (outer lanes sit well past +/- 4096).
void test_position_slider() {
    PositionSliderSpan span = position_slider_span(0);
    require(span.low == -kPositionSliderRange && span.high == kPositionSliderRange,
            "a centred object keeps the +/- 4096 track");
    span = position_slider_span(1000);
    require(span.low == -kPositionSliderRange && span.high == kPositionSliderRange,
            "an object inside the fine range keeps the default track");
    span = position_slider_span(9000);
    require(span.low == -kPositionSliderRange && span.high == 9000 + kPositionSliderRange,
            "an outer-lane object drags around where it is");
    span = position_slider_span(-12000);
    require(span.low == -12000 - kPositionSliderRange && span.high == kPositionSliderRange,
            "a far negative object widens the low end");
    span = position_slider_span(2e6);
    require(span.low == -kPositionSliderRange && span.high == kPositionLimit,
            "the track never passes the wire limit");
    span = position_slider_span(std::numeric_limits<double>::quiet_NaN());
    require(span.low == -kPositionSliderRange && span.high == kPositionSliderRange,
            "a NaN published value keeps the default track");
    require(position_entry(12345.5f, 0) == 12345.5f, "typed entry passes +/- 4096");
    require(position_entry(-250000.0f, 0) == -250000.0f, "typed entry reaches outer lanes");
    require(position_entry(5e6f, 0) == kPositionLimit &&
                position_entry(-5e6f, 0) == -kPositionLimit,
            "typed entry stops at the wire limit");
    require(position_entry(std::numeric_limits<float>::quiet_NaN(), 77) == 77,
            "a NaN entry keeps the saved value");
    require(position_entry(std::numeric_limits<float>::infinity(), 77) == 77 &&
                position_entry(-std::numeric_limits<float>::infinity(), -42) == -42,
            "an infinite entry keeps the saved value");
}

void test_camera_attach_and_natural_falloff() {
    auto row = light_row(701, kWireSpot);
    row.flags |= kRowAttachCamera | kRowNaturalFalloff;
    row.position[0] = 20.0f;
    row.position[1] = 10.0f;
    row.position[2] = 5.0f;
    row.angles[0] = 0.0f;
    row.angles[1] = 0.0f;
    row.angles[2] = 0.0f;
    Item item = decoded_item(row);
    require(item.attach_camera() && item.natural_falloff(),
            "decode keeps attach_camera and natural_falloff");
    const double cam_pos[3] = {100.0, 200.0, 50.0};
    const double cam_ang[3] = {0.0, 90.0, 0.0}; // forward = +Y, right = +X, up = +Z
    Item resolved = item;
    require(resolve_camera_attached_light(resolved, cam_pos, cam_ang),
            "resolve_camera_attached_light resolves camera-mounted light");
    close_to(resolved.position[0], 110.0, "camera-mounted light right offset maps to +X", 1e-3);
    close_to(resolved.position[1], 220.0, "camera-mounted light forward offset maps to +Y", 1e-3);
    close_to(resolved.position[2], 55.0, "camera-mounted light up offset maps to +Z", 1e-3);
    close_to(resolved.angles[1], 90.0, "camera-mounted light inherits camera yaw", 1e-3);

    BarnLight natural_barn{}, linear_barn{};
    Item linear_item = item;
    linear_item.flags &= ~kRowNaturalFalloff;
    require(build_barn_light(item, natural_barn) && build_barn_light(linear_item, linear_barn),
            "natural falloff barn light builds");
    require(desc_f32(natural_barn.descs[0].data(), 0xCC) !=
                desc_f32(linear_barn.descs[0].data(), 0xCC),
            "natural falloff widens the range fade skirt");

    unsigned char spot_nat[kLightDescBytes]{}, spot_lin[kLightDescBytes]{};
    require(build_light_desc(item, spot_nat) && build_light_desc(linear_item, spot_lin),
            "spot light desc builds for both falloff modes");
    close_to(desc_f32(spot_nat, 0x20), 2.0, "natural falloff sets local desc falloff to 2.0");
    close_to(desc_f32(spot_lin, 0x20), 1.0, "linear falloff keeps local desc falloff at 1.0");
}

void test_shadow_light_debounce_refresh() {
    Item spot = decoded_item(light_row(801, kWireSpot));
    require(light_needs_shadow_refresh(spot), "visible shadowed spot is eligible");

    Item hidden = spot;
    hidden.flags &= ~kRowVisible;
    require(!light_needs_shadow_refresh(hidden), "hidden light is not eligible");

    Item unshadowed = spot;
    unshadowed.flags &= ~kRowShadows;
    require(!light_needs_shadow_refresh(unshadowed), "unshadowed light is not eligible");

    Item cam_light = spot;
    cam_light.flags |= kRowAttachCamera;
    require(!light_needs_shadow_refresh(cam_light), "camera-attached light skips respawn");

    Item prop = decoded_item(prop_row(802, "models/props_street/crate.vmdl_c"));
    require(!light_needs_shadow_refresh(prop), "props do not use light shadow refresh");

    LiveItem live{};
    live.uid = spot.uid;
    live.flags = spot.flags;
    live.light_type = spot.light_type;
    for (int i = 0; i < 3; ++i) {
        live.position[i] = spot.position[i];
        live.angles[i] = spot.angles[i];
        live.color[i] = spot.color[i];
    }
    live.scale = spot.scale;
    live.intensity = spot.intensity;
    live.radius = spot.radius;
    live.inner_cone = spot.inner_cone;
    live.outer_cone = spot.outer_cone;
    live.softness = spot.softness;
    live.soft_y = spot.soft_y;
    live.luminaire_scale = spot.luminaire_scale;
    live.is_light = true;
    live.state = LiveState::Spawned;

    // Pure color/intensity/fog tweaks do not alter shadow geometry.
    Item tint_only = spot;
    tint_only.color[0] = 0.25f;
    tint_only.intensity = 9.0f;
    tint_only.flags |= kRowVolumetricFog | kRowPlayers | kRowNaturalFalloff;
    require(!light_shadow_geometry_changed(live, tint_only),
            "color/intensity/fog edits do not trigger shadow respawn");

    // Moving, rotating, resizing, or reshaping cone/softness does.
    Item moved = spot;
    moved.position[0] += 12.0f;
    require(light_shadow_geometry_changed(live, moved), "position move triggers shadow refresh");

    Item turned = spot;
    turned.angles[1] += 15.0f;
    require(light_shadow_geometry_changed(live, turned), "angle change triggers shadow refresh");

    Item wider = spot;
    wider.outer_cone = 60.0f;
    require(light_shadow_geometry_changed(live, wider), "cone change triggers shadow refresh");

    Item longer = spot;
    longer.radius = 900.0f;
    require(light_shadow_geometry_changed(live, longer), "radius change triggers shadow refresh");

    LiveItem was_unshadowed = live;
    was_unshadowed.flags &= ~kRowShadows;
    require(light_shadow_geometry_changed(was_unshadowed, spot),
            "enabling shadows triggers shadow refresh");

    // Debounce timing: never fires early, postpones while dragging or playing, fires 150ms after settle.
    ShadowRefreshState state{};
    require(!advance_shadow_refresh(state, 10.0, false, false), "unarmed state never fires");

    arm_shadow_refresh(state, 10.0);
    require(state.pending, "arm sets pending");
    require(!advance_shadow_refresh(state, 10.100, false, false), "does not fire before 150ms");
    require(!advance_shadow_refresh(state, 10.149, false, false), "still waiting at 149ms");

    // Holding a gizmo drag postpones the deadline past release.
    require(!advance_shadow_refresh(state, 10.500, true, false),
            "active drag suppresses respawn even past initial deadline");
    require(!advance_shadow_refresh(state, 10.600, false, false),
            "post-drag settle waits full 150ms after drag ends");
    require(advance_shadow_refresh(state, 10.650, false, false),
            "fires once 150ms after drag release");

    // Playback/scrubbing/shot capture also suppresses and postpones cleanly.
    arm_shadow_refresh(state, 20.0);
    require(!advance_shadow_refresh(state, 21.0, false, true),
            "playback/capture suppresses respawn");
    require(!advance_shadow_refresh(state, 21.100, false, false),
            "waits 150ms after playback stops");
    require(advance_shadow_refresh(state, 21.150, false, false),
            "fires 150ms after playback stops");

    // Re-arming on continuous slider edits pushes deadline forward.
    arm_shadow_refresh(state, 30.0);
    arm_shadow_refresh(state, 30.100);
    require(!advance_shadow_refresh(state, 30.200, false, false),
            "re-arming resets the 150ms window");
    require(advance_shadow_refresh(state, 30.250, false, false),
            "fires 150ms after final slider edit");

    // Clearing cancels immediately.
    clear_shadow_refresh(state);
    require(!state.pending && !advance_shadow_refresh(state, 99.0, false, false),
            "clear cancels pending refresh");

    // Non-finite times fail closed.
    arm_shadow_refresh(state, std::numeric_limits<double>::quiet_NaN());
    require(!state.pending, "NaN timestamp does not arm");
}

void test_decal_shadow_sanity_checks() {
    auto write_u32 = [](unsigned char* buf, std::size_t off, std::uint32_t value) {
        buf[off + 0] = static_cast<unsigned char>(value & 0xFFu);
        buf[off + 1] = static_cast<unsigned char>((value >> 8) & 0xFFu);
        buf[off + 2] = static_cast<unsigned char>((value >> 16) & 0xFFu);
        buf[off + 3] = static_cast<unsigned char>((value >> 24) & 0xFFu);
    };
    std::array<unsigned char, kDropUpdateOffsetScanBytes> body{};
    write_u32(body.data(), 0xA9, std::uint32_t(kDecalOwner));
    write_u32(body.data(), 0x1A6, std::uint32_t(kDecalTransformHash));
    write_u32(body.data(), 0x1AC, std::uint32_t(kDecalDirty));
    write_u32(body.data(), 0x1E5, std::uint32_t(kDecalBox1Mins));
    write_u32(body.data(), 0x2BF, std::uint32_t(kDecalBox1Maxs));
    require(drop_update_offsets_sane(body.data(), body.size()),
            "valid 6905/6909/6912-like drop_update body passes offset check");
    require(!drop_update_offsets_sane(body.data(), body.size() - 1),
            "short drop_update buffer is rejected");
    require(!drop_update_offsets_sane(nullptr, body.size()), "null body is rejected");

    // Missing dirty pair proximity fails closed.
    auto broken = body;
    write_u32(broken.data(), 0x1AC, 0);
    write_u32(broken.data(), 0x3F0, std::uint32_t(kDecalDirty));
    require(!drop_update_offsets_sane(broken.data(), broken.size()),
            "unpaired hash/dirty offsets fail closed");

    // Missing box1 maxs fails closed.
    auto no_maxs = body;
    write_u32(no_maxs.data(), 0x2BF, 0);
    require(!drop_update_offsets_sane(no_maxs.data(), no_maxs.size()),
            "missing box1 maxs offset fails closed");

    // Runtime CShadowDecalSceneObject field validation.
    const float box_mins[3] = {-32.0f, -32.0f, 0.0f};
    const float box_maxs[3] = {32.0f, 32.0f, 80.0f};
    const float owner_mins[3] = {-24.0f, -24.0f, 0.0f};
    const float owner_maxs[3] = {24.0f, 24.0f, 72.0f};
    require(drop_shadow_decal_sane(box_mins, box_maxs, 0, owner_mins, owner_maxs),
            "valid decal with dirty=0 passes");
    require(drop_shadow_decal_sane(box_mins, box_maxs, 1, owner_mins, owner_maxs),
            "valid decal with dirty=1 passes");
    require(!drop_shadow_decal_sane(box_mins, box_maxs, 2, owner_mins, owner_maxs),
            "non-boolean dirty byte fails closed");

    const float bad_order[3] = {40.0f, -32.0f, 0.0f};
    require(!drop_shadow_decal_sane(bad_order, box_maxs, 0, owner_mins, owner_maxs),
            "inverted decal AABB fails closed");

    const float nan_box[3] = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};
    require(!drop_shadow_decal_sane(nan_box, box_maxs, 0, owner_mins, owner_maxs),
            "NaN decal bounds fail closed");

    const float far_mins[3] = {5000.0f, 5000.0f, 0.0f};
    const float far_maxs[3] = {5064.0f, 5064.0f, 80.0f};
    require(!drop_shadow_decal_sane(far_mins, far_maxs, 0, owner_mins, owner_maxs),
            "decal box far from owner bounds fails closed");
}

int main() {
    try {
        test_wire_layout();
        test_kelvin();
        test_light_softness();
        test_camera_attach_and_natural_falloff();
        test_shadow_light_debounce_refresh();
        test_decal_shadow_sanity_checks();
        test_decode();
        test_model_paths();
        test_light_type_mapping();
        test_transform();
        test_light_desc();
        test_shadow_flags();
        test_light_mode();
        test_owner_policy();
        test_drag_override();
        test_drag_override_reconcile();
        test_reconciler();
        test_plumes();
        test_volumetric_fog_and_light_ext();
        test_barn_lights();
        test_light_cast_shadows_all_types();
        test_scene_shadow_budget();
        test_trackball_rotate();
        test_surface_snap();
        test_position_slider();
        std::cout << "scene sandbox tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cout << "scene sandbox tests failed: " << error.what() << '\n';
        return 1;
    }
}
