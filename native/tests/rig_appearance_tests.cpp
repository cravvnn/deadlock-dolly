// Appearance: the DLYRIG01 bodygroups row (0x105) and the bone-parented prop
// row (0x106), the mesh group labels and mask edits, the curated hero extra
// props, the attach points and the bone-parented prop transform (it follows
// the root, FK, limb IK and a clip-like pose, stays finite and falls back
// safely on a missing bone). With the game installed it reads m_meshGroups and
// m_nDefaultMeshGroupMask of all 56 bundled characters with no error and checks
// that every curated hero prop path exists in pak01_dir.vpk.
//
// `rig_appearance_tests --dump` prints every bundled character's mesh groups
// and default mask as JSON lines.
#include "dolly_rig_appearance.hpp"
#include "dolly_rig_constraints.hpp"
#include "dolly_rig_ik.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_vnmclip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <stdlib.h>
#endif

using namespace dolly::rig;
namespace ss = dolly::scene_sandbox;

namespace {

int gChecks = 0;

void require(bool value, const std::string& message) {
    ++gChecks;
    if (!value)
        throw std::runtime_error(message);
}

bool near(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance; }

double quat_degrees(const Quat& a, const Quat& b) {
    const double d = std::abs(double(a.x) * b.x + double(a.y) * b.y + double(a.z) * b.z +
                              double(a.w) * b.w);
    return 2.0 * std::acos(std::min(1.0, d)) * 57.29577951308232;
}

BoneTransform at(float x, float y, float z) {
    BoneTransform t{};
    t.position[0] = x;
    t.position[1] = y;
    t.position[2] = z;
    return t;
}

// A small character facing +X with both arms, legs, a head and a spine.
Skeleton character() {
    Skeleton s;
    auto add = [&](const std::string& name, int parent, BoneTransform local) {
        s.names.push_back(name);
        s.parents.push_back(std::int16_t(parent));
        s.bind_local.push_back(local);
        return int(s.names.size() - 1);
    };
    const int root = add("root_motion", -1, at(0, 0, 0));
    const int pelvis = add("pelvis", root, at(0, 0, 40));
    const int spine0 = add("spine_0", pelvis, at(0, 0, 6));
    const int spine1 = add("spine_1", spine0, at(0, 0, 8));
    const int neck = add("neck_0", spine1, at(0, 0, 8));
    add("head", neck, at(0, 0, 4));
    for (int side = 0; side < 2; ++side) {
        const std::string sfx = side ? "_R" : "_L";
        const float y = side ? -1.0f : 1.0f;
        const int upper = add("leg_upper" + sfx, pelvis, at(0, 5 * y, -2));
        const int lower = add("leg_lower" + sfx, upper, at(0.8f, 0, -18));
        const int ankle = add("ankle" + sfx, lower, at(-0.8f, 0, -18));
        add("ball" + sfx, ankle, at(4, 0, -2));
        const int clav = add("clavicle" + sfx, spine1, at(0, 3 * y, 6));
        const int arm = add("arm_upper" + sfx, clav, at(0, 4 * y, 0));
        const int fore = add("arm_lower" + sfx, arm, at(-0.8f, 0.5f * y, -11));
        add("hand" + sfx, fore, at(0.8f, 0, -10));
    }
    return s;
}

// ----- wire rows ---------------------------------------------------------------------

void test_mesh_rows() {
    const std::uint64_t masks[] = {0ull, 1ull, 0xBull, 0xFFFFFFull, 0x1000000ull,
                                   0x8000000000000000ull, ~0ull, 0x0123456789ABCDEFull};
    for (std::uint64_t mask : masks) {
        MeshGroupMask in{true, mask};
        float v[3]{};
        require(encode_mesh_row(in, v), "mesh row encodes");
        for (float f : v)
            require(f >= 0.0f && f < 16777216.0f && f == std::floor(f),
                    "mesh row values are exact integers below 2^24");
        MeshGroupMask out;
        require(decode_mesh_row(v, out) && out.active && out.mask == mask,
                "mesh row round-trips");
    }
    float v[3]{};
    require(!encode_mesh_row(MeshGroupMask{}, v), "a default mask sends no row");
    const float no_flag[3] = {1, 0, 0};
    const float stray[3] = {1, 0, float(kMeshGroupValid | (1u << 17))};
    const float fraction[3] = {1.5f, 0, float(kMeshGroupValid)};
    const float negative[3] = {-1, 0, float(kMeshGroupValid)};
    const float huge[3] = {16777216.0f, 0, float(kMeshGroupValid)};
    const float nan[3] = {std::nanf(""), 0, float(kMeshGroupValid)};
    for (const float* bad : {no_flag, stray, fraction, negative, huge, nan}) {
        MeshGroupMask out;
        require(!decode_mesh_row(bad, out) && !out.active, "a bad mesh row is rejected");
    }
    // Zero (everything hidden) is a real mask, distinct from the default.
    MeshGroupMask hidden{true, 0};
    require(encode_mesh_row(hidden, v) && v[2] == float(kMeshGroupValid), "a zero mask is sent");
    require(!hidden.same(MeshGroupMask{}) && MeshGroupMask{}.same(MeshGroupMask{false, 7}),
            "zero differs from default; inactive masks compare equal");
    require(kMeshGroupKey == 0x105 && kAttachKey == 0x106, "row kinds 0x105 and 0x106");
}

void test_attach_rows() {
    for (std::uint32_t parent : {1u, 2u, 65535u, 65536u, 0x00ABCDEFu, 0xFFFFFFFFu}) {
        for (std::size_t point = 0; point < kAttachPointCount; ++point) {
            PropAttach in{parent, AttachPoint(point)};
            std::uint32_t key = 0;
            float v[3]{};
            require(encode_attach_row(in, 7, key, v), "attach row encodes");
            require(is_attach_key(key) && !is_ik_key(key) && !is_bone_key(key),
                    "attach key is its own kind");
            PropAttach out;
            require(decode_attach_row(key, v, 7, out) && out.same(in), "attach row round-trips");
        }
    }
    std::uint32_t key = 0;
    float v[3]{};
    require(!encode_attach_row(PropAttach{}, 7, key, v), "a free prop sends no row");
    require(!encode_attach_row(PropAttach{7, AttachPoint::Head}, 7, key, v),
            "a prop never rides on itself");
    PropAttach out;
    const float good[3] = {5, 0, 0};
    require(!decode_attach_row(kAttachKey | (5u << 16), good, 7, out),
            "a bone row with the bare bone bit");
    require(!decode_attach_row(kAttachKey | (1u << 24), good, 7, out), "stray key bits");
    require(!decode_attach_row(kAttachKey, good, 5, out), "a self parent");
    const float zero[3] = {0, 0, 0};
    require(!decode_attach_row(kAttachKey, zero, 7, out), "a zero parent");
    const float tail[3] = {5, 0, 1};
    require(!decode_attach_row(kAttachKey, tail, 7, out), "a non-zero third value");
    const float big[3] = {70000, 0, 0};
    require(!decode_attach_row(kAttachKey, big, 7, out), "a low word above 16 bits");
    require(decode_attach_row(kAttachKey, good, 7, out) && out.parent == 5, "first row");
    require(!decode_attach_row(kAttachKey | (2u << 16), good, 7, out), "a second row");
}

// Any-bone attachment: the 0x106 row with point 5 carries a full bone key
// exactly; socket rows keep their legacy bytes.
void test_attach_bone_rows() {
    // Legacy socket rows are byte-identical to the original encoding.
    {
        std::uint32_t key = 0;
        float v[3]{};
        require(encode_attach_row(PropAttach{0x00012345u, AttachPoint::Chest}, 7, key, v) &&
                    key == (kAttachKey | (4u << 16)) && v[0] == float(0x2345) &&
                    v[1] == float(0x0001) && v[2] == 0.0f,
                "a socket row keeps the legacy encoding");
    }
    const char* names[] = {"weapon_r", "spine_2", "head", "hand_R", "jaw", "ankle_L"};
    for (const char* name : names) {
        for (std::uint32_t parent : {1u, 65536u, 0xFFFFFFFFu}) {
            PropAttach in;
            in.parent = parent;
            in.bone = bone_key(name);
            std::uint32_t key = 0;
            float v[3]{};
            require(encode_attach_row(in, 7, key, v), std::string("bone row encodes ") + name);
            require(is_attach_key(key) && !is_bone_key(key) && ((key >> 16) & 0xFFu) == 5u,
                    "a bone row is an attach row with point 5");
            require(v[2] == std::floor(v[2]) && v[2] >= 0 && v[2] <= 16777215.0f,
                    "the low 24 key bits are an exact float");
            PropAttach out;
            require(decode_attach_row(key, v, 7, out) && out.same(in) && out.on_bone() &&
                        out.bone == in.bone && out.parent == parent,
                    std::string("bone row round-trips ") + name);
        }
    }
    // The bare bit, a socket with bone bits and an unknown point are refused.
    PropAttach bare;
    bare.parent = 3;
    bare.bone = kBoneKeyBit;
    std::uint32_t key = 0;
    float v[3]{};
    require(!encode_attach_row(bare, 7, key, v), "the bare bone bit is not a bone");
    PropAttach out;
    const float good[3] = {5, 0, 0};
    require(!decode_attach_row(kAttachKey | (6u << 16), good, 7, out), "point 6 is unknown");
    const float frac[3] = {5, 0, 12.5f};
    require(!decode_attach_row(kAttachKey | (5u << 16) | (3u << 24), frac, 7, out),
            "a fractional bone word");
    const float big[3] = {5, 0, 16777216.0f};
    require(!decode_attach_row(kAttachKey | (5u << 16), big, 7, out), "a bone word above 24 bits");
    require(!decode_attach_row(kAttachKey | (2u << 16) | (1u << 24), good, 7, out),
            "a socket row with bone bits");
    // A socket and a bone on the same parent are different attachments.
    PropAttach socket{3, AttachPoint::Head};
    PropAttach bone = socket;
    bone.bone = bone_key("head");
    require(!socket.same(bone) && !bone.same(socket), "socket and bone differ");
    // Through the whole block: old socket rows and new bone rows side by side.
    RigWireBlock block{};
    std::memcpy(block.header.magic, kWireMagic, sizeof(kWireMagic));
    block.header.abi = kWireAbi;
    block.header.sequence = 2;
    encode_attach_row(PropAttach{3, AttachPoint::HandR}, 9, key, v);
    block.rows[0] = RigWireRow{9, key, {v[0], v[1], v[2]}};
    PropAttach spine;
    spine.parent = 3;
    spine.bone = bone_key("spine_2");
    encode_attach_row(spine, 10, key, v);
    block.rows[1] = RigWireRow{10, key, {v[0], v[1], v[2]}};
    block.header.count = 2;
    PoseConfig config;
    require(decode(block, config) && config.rejected == 0, "mixed attach block decodes");
    const Pose* nine = config.find(9);
    const Pose* ten = config.find(10);
    require(nine && !nine->attach.on_bone() && nine->attach.point == AttachPoint::HandR,
            "the socket prop decodes as before");
    require(ten && ten->attach.on_bone() && ten->attach.bone == bone_key("spine_2"),
            "the bone prop rides on spine_2");
}

// The Attachment action's packed value is an exact integer below 2^53.
void test_attach_requests() {
    const std::uint32_t targets[] = {0, 4, bone_key("spine_2"), 0xFFFFFFFFu};
    for (std::uint32_t target : targets)
        for (std::uint32_t index : {0u, 7u, 63u}) {
            AttachRequest in;
            in.index = index;
            in.op = kAttachOpAttach;
            in.parent = index == 7 ? 8u : 7u;
            in.target = target;
            const double value = encode_attach_request(in);
            require(value == std::floor(value) && value < 9007199254740992.0,
                    "an attach request is an exact integer");
            AttachRequest out;
            require(decode_attach_request(value, out) && out.index == in.index &&
                        out.op == in.op && out.parent == in.parent && out.target == in.target,
                    "an attach request round-trips");
        }
    AttachRequest detach;
    detach.index = 12;
    AttachRequest out;
    require(decode_attach_request(encode_attach_request(detach), out) && out.index == 12 &&
                out.op == kAttachOpDetach,
            "a detach request round-trips");
    AttachRequest bad = detach;
    bad.target = 2;
    require(!decode_attach_request(encode_attach_request(bad), out), "a detach with a target");
    bad = AttachRequest{5, kAttachOpAttach, 6, 5};
    require(!decode_attach_request(encode_attach_request(bad), out), "socket 5 is not a socket");
    bad = AttachRequest{5, kAttachOpAttach, 6, kBoneKeyBit};
    require(!decode_attach_request(encode_attach_request(bad), out), "the bare bone bit");
    bad = AttachRequest{5, kAttachOpAttach, 5, 0};
    require(!decode_attach_request(encode_attach_request(bad), out), "a prop on itself");
    bad = AttachRequest{5, 2, 6, 0};
    require(!decode_attach_request(encode_attach_request(bad), out), "an unknown op");
    require(!decode_attach_request(1.5, out) && !decode_attach_request(-64, out) &&
                !decode_attach_request(std::nan(""), out),
            "a malformed request value");
}

// Resolve, keep-world, detach bake and gizmo drags through a bone frame.
void test_attach_frames() {
    const std::vector<std::string> names{"root", "pelvis", "spine_2", "hand_R"};
    require(find_bone_key(names, bone_key("SPINE_2")) == 2 &&
                find_bone_key(names, bone_key("weapon")) == -1 &&
                find_bone_key(names, 0x106) == -1,
            "bone keys find their skeleton index (case-insensitive)");
    std::vector<BoneTransform> frames(names.size());
    for (std::size_t i = 0; i < frames.size(); ++i)
        frames[i] = at(float(i) * 10, 0, float(i) * 20);
    const float yaw[3] = {30, 120, -15};
    BoneTransform turned{};
    require(local_transform(frames[2].position, yaw, 1.25f, turned), "turned spine");
    frames[2] = turned;
    BoneTransform sockets[kAttachPointCount]{};
    sockets[std::size_t(AttachPoint::HandR)] = at(1, 2, 3);
    PropAttach attach;
    attach.parent = 4;
    attach.point = AttachPoint::HandR;
    BoneTransform frame{};
    require(resolve_attach_frame(attach, names, frames, sockets, 1u, frame) &&
                frame.position[2] == 3,
            "a socket resolves to its frame");
    require(!resolve_attach_frame(attach, names, frames, sockets, 0u, frame),
            "an unsolved socket does not resolve");
    attach.bone = bone_key("spine_2");
    require(resolve_attach_frame(attach, names, frames, sockets, 0u, frame) &&
                quat_degrees(frame.rotation, turned.rotation) < 1e-3 &&
                near(frame.scale, 1.25, 1e-6),
            "any bone resolves to its live world frame");
    attach.bone = bone_key("weapon");
    BoneTransform untouched = at(-7, -7, -7);
    require(!resolve_attach_frame(attach, names, frames, sockets, 1u, untouched) &&
                untouched.position[0] == -7,
            "a bone the skeleton lacks falls back (no frame, no NaN)");
    attach.bone = bone_key("pelvis");
    frames[1].position[0] = std::nanf("");
    require(!resolve_attach_frame(attach, names, frames, sockets, 1u, untouched),
            "a non-finite bone frame never resolves");
    require(!resolve_attach_frame(PropAttach{}, names, frames, sockets, 1u, untouched),
            "a free prop has no frame");

    // Keep world pose: world -> local -> world is the identity, so attaching
    // never makes the prop jump; detach bakes the same world pose back.
    const double world[7] = {140.0, -35.5, 72.25, 12.0, -64.0, 8.0, 1.5};
    double local[7]{}, back[7]{};
    require(attached_pose_to_local(turned, world, local, ss::kScaleMin, ss::kScaleMax),
            "keep world pose converts into the bone frame");
    require(near(local[6], 1.5 / 1.25, 1e-6), "local scale divides by the bone scale");
    require(attached_pose_to_world(turned, local, back), "detach bakes the world pose");
    for (int axis = 0; axis < 3; ++axis)
        require(near(back[axis], world[axis], 1e-3), "keep world: no positional jump");
    BoneTransform want{}, got{};
    const float want_angles[3] = {float(world[3]), float(world[4]), float(world[5])};
    const float got_angles[3] = {float(back[3]), float(back[4]), float(back[5])};
    const float origin[3]{};
    require(local_transform(origin, want_angles, 1, want) &&
                local_transform(origin, got_angles, 1, got) &&
                quat_degrees(want.rotation, got.rotation) < 0.05,
            "keep world: no rotational jump");
    require(near(back[6], world[6], 1e-5), "keep world: no scale jump");

    // A viewport drag on an attached prop: a world-space translate / rotate /
    // scale of the gizmo becomes the bone-local offset that renders there.
    double dragged[7] = {world[0] + 16, world[1] - 8, world[2] + 4, world[3], world[4] + 45,
                         world[5], world[6] * 2};
    double dragged_local[7]{}, shown[7]{};
    require(attached_pose_to_local(turned, dragged, dragged_local, ss::kScaleMin,
                                   ss::kScaleMax) &&
                attached_pose_to_world(turned, dragged_local, shown),
            "a gizmo drag converts through the bone");
    for (int axis = 0; axis < 3; ++axis)
        require(near(shown[axis], dragged[axis], 1e-3), "the dragged prop lands under the cursor");
    require(near(shown[6], dragged[6], 1e-5) && near(dragged_local[6], world[6] * 2 / 1.25, 1e-5),
            "S scales an attached prop in world and local terms");
    const double delta[3] = {dragged_local[0] - local[0], dragged_local[1] - local[1],
                             dragged_local[2] - local[2]};
    float rotated[3]{};
    const float world_delta[3] = {16, -8, 4};
    quat_rotate(quat_conjugate(turned.rotation), world_delta, rotated);
    for (int axis = 0; axis < 3; ++axis)
        require(near(delta[axis], rotated[axis] / 1.25, 1e-3),
                "a world translate is the inverse-bone-rotated local delta");
    // Scale clamps to the editor range and a degenerate world scale fails.
    double huge[7] = {0, 0, 0, 0, 0, 0, 1000};
    require(attached_pose_to_local(turned, huge, local, ss::kScaleMin, ss::kScaleMax) &&
                local[6] == double(ss::kScaleMax),
            "local scale clamps");
    huge[6] = 0;
    require(!attached_pose_to_local(turned, huge, local, ss::kScaleMin, ss::kScaleMax),
            "a zero world scale is refused");
}

void test_block() {
    RigWireBlock block{};
    std::memcpy(block.header.magic, kWireMagic, sizeof(kWireMagic));
    block.header.abi = kWireAbi;
    block.header.sequence = 4;
    std::uint32_t n = 0;
    const auto push = [&](std::uint32_t uid, std::uint32_t key, const float v[3]) {
        block.rows[n++] = RigWireRow{uid, key, {v[0], v[1], v[2]}};
    };
    float mesh[3]{};
    encode_mesh_row(MeshGroupMask{true, 0x5}, mesh);
    push(3, kMeshGroupKey, mesh);
    push(3, kMeshGroupKey, mesh);  // a second bodygroups row
    float hidden[3]{};
    encode_mesh_row(MeshGroupMask{true, 0}, hidden);
    push(4, kMeshGroupKey, hidden);
    std::uint32_t key = 0;
    float attach[3]{};
    encode_attach_row(PropAttach{3, AttachPoint::HandL}, 9, key, attach);
    push(9, key, attach);
    const float reserved[3] = {0, 0, 0};
    push(10, kMeshGroupKey, reserved);  // the pre-M4 reserved zero row
    block.header.count = n;
    PoseConfig config;
    require(decode(block, config), "block decodes");
    const Pose* three = config.find(3);
    require(three && three->mesh.active && three->mesh.mask == 0x5 && !three->edited(),
            "bodygroups on 3, not a pose edit");
    const Pose* four = config.find(4);
    require(four && four->mesh.active && four->mesh.mask == 0 && !four->empty(),
            "a zero mask keeps its entry");
    const Pose* nine = config.find(9);
    require(nine && nine->attach.parent == 3 && nine->attach.point == AttachPoint::HandL,
            "the prop rides on 3's left hand");
    require(!config.find(10) && config.rejected == 2, "second and flagless rows rejected");
}

// ----- labels, masks and the prop table --------------------------------------------------

void test_labels_and_masks() {
    require(mesh_group_label("weapon_front") == "Weapon front", "label");
    require(mesh_group_label("default") == "Default", "label default");
    require(mesh_group_label("__") == "Group" && mesh_group_label("") == "Group", "empty label");
    require(mesh_group_label("Stage_2-Body") == "Stage 2 body", "label separators");
    require(mesh_group_label(std::string(80, 'a')).size() <= 40, "label is bounded");
    {
        const MeshGroupChoice hook = parse_mesh_group("hand_@1_#&hook");
        require(hook.bodygroup == "hand" && hook.choice == 1 && hook.label == "Hook", "parse choice");
        const MeshGroupChoice lone = parse_mesh_group("autodefault");
        require(lone.bodygroup == "autodefault" && lone.choice == -1 && lone.label.empty(),
                "parse lone group");
        require(parse_mesh_group("_@1_#&x").choice == -1 && parse_mesh_group("a_@x_#&b").choice == -1 &&
                    parse_mesh_group("a_@_#&b").choice == -1 && parse_mesh_group("a_@1").choice == -1,
                "malformed choices stay lone");
        MeshGroups bebop;
        bebop.names = {"default_@0_#&body",       "hand_@0_#&default_hand",
                       "hand_@1_#&hook",          "weapon_front_@0_#&empty",
                       "weapon_front_@1_#&gun_front_choice", "weapon_base_@0_#&empty",
                       "weapon_base_@1_#&gun_base_choice"};
        bebop.default_mask = 0x2b;
        bebop.valid = true;
        const std::vector<Bodygroup> bodies = bodygroups(bebop);
        require(bodies.size() == 4, "bebop bodygroups");
        require(bodies[2].choices[1] == "Gun front" && bodies[2].choices[0] == "Empty",
                "choice labels drop a trailing choice");
        require(parse_mesh_group("flame_hair_@1_#&flame_hair_on").label == "On",
                "choice labels drop their bodygroup");
        require(parse_mesh_group("hand_@0_#&hand").label == "Hand", "a bare repeat stays");
        MeshGroups warden;
        warden.names = {"low_violence_@0_#&off", "low_violence_@1_#&on", "autodefault"};
        require(bodygroups(warden).size() == 1, "autodefault is never offered");
        require(bodies[1].label == "Hand" && bodies[1].groups.size() == 2 &&
                    bodies[1].groups[0] == 1 && bodies[1].groups[1] == 2 &&
                    bodies[1].choices[1] == "Hook",
                "hand bodygroup");
        require(bodies[0].groups.size() == 1, "lone choice bodygroup");
        // Pick the hook: bit 2 on, bit 1 off, everything else unchanged.
        require(with_bodygroup_choice(0x2b, bodies[1], 1) == 0x2d, "pick hook");
        require(with_bodygroup_choice(0x2d, bodies[1], 0) == 0x2b, "pick default hand");
        require(with_bodygroup_choice(0x2b, bodies[1], 9) == 0x2b, "pick past the choices");
        // Out of order choices still list in choice order.
        MeshGroups swapped;
        swapped.names = {"x_@1_#&b", "x_@0_#&a"};
        const std::vector<Bodygroup> s2 = bodygroups(swapped);
        require(s2.size() == 1 && s2[0].groups[0] == 1 && s2[0].choices[0] == "A",
                "choice order");
    }
    require(with_mesh_group(0b1011, 1, false) == 0b1001 && with_mesh_group(0b1001, 2, true) == 0b1101,
            "toggle one group");
    require(with_mesh_group(5, 64, true) == 5, "an index past 63 changes nothing");
    require(with_mesh_group(0, 63, true) == 0x8000000000000000ull, "bit 63");
    MeshGroups groups;
    groups.names = {"a", "b", "c"};
    require(groups.all_bits() == 0x7, "all bits");
    require(effective_mesh_mask(MeshGroupMask{}, 0x3) == 0x3 &&
                effective_mesh_mask(MeshGroupMask{true, 0}, 0x3) == 0,
            "picked over default");
}

// A model whose default mask covers every mesh leaves the spawned object's
// mask at ~0: the drawer must read that as the model default, light one pill
// per bodygroup and still let a click move "Gun: Model" to "Gun: Empty".
void test_spawn_mask_normalization() {
    MeshGroups hero;
    hero.names = {"body_@0_#&body", "gun_@0_#&model", "gun_@1_#&empty"};
    hero.default_mask = 0x3;
    hero.valid = true;
    require(hero.all_bits() == 0x7, "three groups");
    require(spawn_mesh_default(true, ~0ull, &hero) == 0x3, "an all-set spawn read is the default");
    require(spawn_mesh_default(false, 0x5, &hero) == 0x3, "no spawn read is the default");
    require(spawn_mesh_default(true, 0x5, &hero) == 0x5, "a real spawn read stands");
    require(spawn_mesh_default(true, 0xf5, &hero) == 0x5, "a spawn read is trimmed to the groups");
    require(spawn_mesh_default(true, 0x5, nullptr) == 0x5 &&
                spawn_mesh_default(true, ~0ull, nullptr) == ~0ull,
            "no groups read yet");
    const std::vector<Bodygroup> bodies = bodygroups(hero);
    require(bodies.size() == 2 && bodies[1].label == "Gun" && bodies[1].groups.size() == 2,
            "gun bodygroup");
    const Bodygroup& gun = bodies[1];
    // Both choices lit (the raw ~0 mask): one pill is active, and picking
    // Empty still changes the mask.
    const std::uint64_t both = ~0ull & hero.all_bits();
    require(both == 0x7, "masked to the groups");
    require(bodygroup_current(both, gun) == 0, "one active pill when both are lit");
    const std::uint64_t empty = with_bodygroup_choice(both, gun, 1);
    require(empty == 0x5 && empty != both, "model -> empty commits");
    require(bodygroup_current(empty, gun) == 1, "empty is active");
    const std::uint64_t model = with_bodygroup_choice(both, gun, 0);
    require(model == 0x3 && model != both, "clicking the lit pill still clears the other choice");
    require(with_bodygroup_choice(model, gun, 0) == model, "the active pill is a no-op");
    require(bodygroup_current(0x1, gun) == -1, "no choice lit");
    // Stray bits past the model's groups never survive a commit.
    require((with_bodygroup_choice(~0ull, gun, 1) & hero.all_bits()) == 0x5, "high bits masked");
}

void test_prop_table() {
    std::size_t count = 0;
    const HeroProp* props = hero_props(count);
    require(props && count >= 10, "curated props");
    std::set<std::string> models;
    for (std::size_t id = 0; id < count; ++id) {
        const HeroProp& p = props[id];
        const std::string model = p.model;
        require(model.rfind("models/", 0) == 0 && model.size() > 7 &&
                    model.compare(model.size() - 7, 7, ".vmdl_c") == 0,
                std::string("stock path: ") + p.model);
        require(models.insert(model).second, "every prop once");
        require(p.point < AttachPoint::Count, "valid point");
        require(std::strlen(p.label) > 0 && std::strlen(p.label) <= 16, "short label");
        for (const char* c = p.label; *c; ++c)
            require(*c >= 0x20 && *c < 0x7F, "ASCII label");
        require(p.scale > 0.0f && std::isfinite(p.position[0]), "finite offset");
        require(hero_prop_model(id, p.model), "matches its own path");
        std::string upper = p.model;
        for (char& c : upper)
            c = c == '/' ? '\\' : char(std::toupper(static_cast<unsigned char>(c)));
        require(hero_prop_model(id, upper), "any case, either slash");
    }
    const auto bebop = hero_props_for("models/heroes_staging/bebop/bebop.vmdl_c");
    require(bebop.size() == 2 && std::string(props[bebop[0]].label) == "Hook Hand" &&
                std::string(props[bebop[1]].label) == "Sticky Bomb",
            "Bebop: Hook Hand and Sticky Bomb");
    const auto billy = hero_props_for("MODELS/HEROES_WIP/PUNKGOAT/PUNKGOAT.VMDL");
    require(billy.size() == 3, "Billy: Chain, Nail and Bat Base");
    require(hero_props_for("models/heroes_staging/haze/haze.vmdl_c").empty(), "Haze: none");
    require(hero_props_for("").empty(), "no model");
    // A prop is never offered for itself.
    require(hero_props_for("models/heroes_staging/bebop/bebop_sticky_bomb.vmdl_c").size() == 1,
            "a hero prop placed alone offers only its sibling");
    require(!hero_prop_model(count, props[0].model), "out-of-range id");
    // Ids 0..21 never shift; the universal stock weapons ride at the end and
    // are nobody's signature prop.
    require(count >= 27 && std::string(props[21].label) == "Pigeon", "signature ids stay put");
    const char* const universal[]{"Haze Dagger", "Riot Shield", "Frag Grenade", "Vindicta Drone",
                                  "Abrams Tome"};
    for (std::size_t i = 0; i < std::size(universal); ++i) {
        const HeroProp& p = props[22 + i];
        require(std::string(p.label) == universal[i] && p.hero[0] == 0, "universal entry");
        for (const char* model : {"models/heroes_staging/bebop/bebop.vmdl_c",
                                  "models/heroes_wip/punkgoat/punkgoat.vmdl_c",
                                  "models/heroes_staging/haze/haze.vmdl_c"}) {
            const auto offered = hero_props_for(model);
            require(std::find(offered.begin(), offered.end(), 22 + i) == offered.end(),
                    "a universal prop is never a signature prop");
        }
    }
    // Any character may hold any entry (cross-hero), never a copy of itself.
    for (std::size_t id = 0; id < count; ++id)
        require(hero_prop_holdable(id, "models/heroes_staging/bebop/bebop.vmdl_c"),
                "Bebop can hold every entry");
    require(!hero_prop_holdable(count, "models/heroes_staging/bebop/bebop.vmdl_c"),
            "out-of-range id is not holdable");
    require(!hero_prop_holdable(0, ""), "no model holds nothing");
    require(!hero_prop_holdable(0, props[0].model), "a prop never holds itself");
}

// ----- composition --------------------------------------------------------------------

void test_transforms() {
    // local_transform agrees with the scene sandbox's own Source transform.
    std::uint32_t seed = 12345;
    const auto rnd = [&](float lo, float hi) {
        seed = seed * 1664525u + 1013904223u;
        return lo + (hi - lo) * float(seed >> 8) / float(1u << 24);
    };
    for (int i = 0; i < 200; ++i) {
        ss::Item item{};
        item.scale = 1.0f;
        for (int a = 0; a < 3; ++a) {
            item.position[a] = rnd(-500, 500);
            item.angles[a] = rnd(-180, 180);
        }
        item.angles[0] = rnd(-89, 89);
        ss::Transform reference{};
        require(ss::build_transform(item, reference), "reference transform");
        BoneTransform local{};
        require(local_transform(item.position, item.angles, item.scale, local), "local transform");
        const Quat q{reference.quat[0], reference.quat[1], reference.quat[2], reference.quat[3]};
        require(quat_degrees(q, local.rotation) < 0.1, "same rotation as build_transform");
        float back[3]{};
        source_angles(local.rotation, back);
        BoneTransform again{};
        require(local_transform(item.position, back, 1.0f, again) &&
                    quat_degrees(again.rotation, local.rotation) < 0.1,
                "source_angles round-trips");
    }
    // Composition: a frame turned 90 degrees about Z and lifted, scale 2.
    BoneTransform frame = at(100, 50, 20);
    const float yaw[3] = {0, 90, 0};
    BoneTransform turn{};
    require(local_transform(frame.position, yaw, 2.0f, turn), "frame");
    frame = turn;
    const float offset[3] = {3, 0, 0}, flat[3] = {0, 0, 0};
    BoneTransform world{};
    require(attached_world(frame, offset, flat, 1.0f, world), "attached world");
    require(near(world.position[0], 100, 1e-3) && near(world.position[1], 56, 1e-3) &&
                near(world.position[2], 20, 1e-3) && near(world.scale, 2, 1e-6),
            "offset turns and scales with the bone");
    float local[3]{};
    const double target[3] = {world.position[0], world.position[1], world.position[2]};
    require(attached_local_position(frame, target, local) && near(local[0], 3, 1e-4) &&
                near(local[1], 0, 1e-4) && near(local[2], 0, 1e-4),
            "world -> local position");
    const float angles[3] = {20, -35, 10};
    require(attached_world(frame, offset, angles, 0.5f, world), "turned prop");
    float world_angles[3]{}, back[3]{};
    source_angles(world.rotation, world_angles);
    require(attached_local_angles(frame, world_angles, back), "world -> local angles");
    BoneTransform a{}, b{};
    local_transform(offset, angles, 1, a);
    local_transform(offset, back, 1, b);
    require(quat_degrees(a.rotation, b.rotation) < 0.1, "local angles round-trip");
    // Non-finite or degenerate input never produces a matrix.
    BoneTransform bad = frame;
    bad.position[1] = std::nanf("");
    require(!attached_world(bad, offset, flat, 1, world), "non-finite frame");
    bad = frame;
    bad.scale = 0;
    require(!attached_world(bad, offset, flat, 1, world), "zero-scale frame");
    bad = frame;
    bad.rotation = Quat{0, 0, 0, 0};
    require(!attached_world(bad, offset, flat, 1, world), "degenerate rotation");
    const float nan3[3] = {std::nanf(""), 0, 0};
    require(!attached_world(frame, nan3, flat, 1, world), "non-finite offset");
    require(!attached_world(frame, offset, flat, -1, world), "negative scale");
    const double far[3] = {std::nan(""), 0, 0};
    require(!attached_local_position(frame, far, local), "non-finite world point");
}

// The prop's world transform as the runtime builds it: root * model[bone] * local.
bool prop_world(const Skeleton& shown, const std::vector<Quat>& deltas, const BoneTransform& root,
                int bone, const float offset[3], BoneTransform& out) {
    std::vector<BoneTransform> model;
    if (bone < 0 || !solve_model(shown, deltas, model) || std::size_t(bone) >= model.size())
        return false;
    const float zero[3]{};
    return attached_world(concat(root, model[std::size_t(bone)]), offset, zero, 1.0f, out);
}

void test_follow() {
    const Skeleton s = character();
    const auto classes = classify(s);
    const RigMap map = build_rig_map(s, classes);
    for (std::size_t p = 0; p < kAttachPointCount; ++p)
        require(attach_bone(map, AttachPoint(p)) >= 0, "every point resolves");
    require(s.names[std::size_t(attach_bone(map, AttachPoint::HandR))] == "hand_R" &&
                s.names[std::size_t(attach_bone(map, AttachPoint::HandL))] == "hand_L" &&
                s.names[std::size_t(attach_bone(map, AttachPoint::Head))] == "head" &&
                s.names[std::size_t(attach_bone(map, AttachPoint::Pelvis))] == "pelvis" &&
                s.names[std::size_t(attach_bone(map, AttachPoint::Chest))] == "spine_1",
            "points name the right bones");
    RigMap empty;
    require(attach_bone(empty, AttachPoint::HandR) == -1 && attach_bone(empty, AttachPoint::Head) == -1,
            "a missing bone resolves to -1");
    const int hand = attach_bone(map, AttachPoint::HandR);
    const float offset[3] = {2, 0, 0};
    // Root: moving and turning the character carries the prop.
    BoneTransform root = at(1000, -200, 64);
    BoneTransform still{}, moved{};
    require(prop_world(s, {}, BoneTransform{}, hand, offset, still), "bind prop");
    const float turn[3] = {0, 90, 0};
    BoneTransform turned{};
    local_transform(root.position, turn, 1.0f, turned);
    require(prop_world(s, {}, turned, hand, offset, moved), "moved prop");
    float expect[3]{};
    quat_rotate(turned.rotation, still.position, expect);
    for (int a = 0; a < 3; ++a)
        require(near(moved.position[a], expect[a] + turned.position[a], 1e-3), "follows the root");
    // FK: raising the right arm moves the prop with the hand.
    Pose raised;
    raised.set_control(Control::ArmRaiseR, 120.0f);
    const auto deltas = pose_deltas(s, map, raised);
    BoneTransform up{};
    require(prop_world(s, deltas, BoneTransform{}, hand, offset, up), "raised prop");
    std::vector<BoneTransform> model;
    solve_model(s, deltas, model);
    const BoneTransform& h = model[std::size_t(hand)];
    float rotated[3]{};
    quat_rotate(h.rotation, offset, rotated);
    for (int a = 0; a < 3; ++a)
        require(near(up.position[a], h.position[a] + rotated[a], 1e-3), "follows FK");
    require(up.position[2] > still.position[2] + 10.0f, "a raised arm lifts the prop");
    // Limb IK: the hand reaches a target and the prop arrives with it.
    const IkRig ik_rig = build_ik_rig(s, map);
    IkReport report;
    require(limb_report(s, {}, ik_rig, {}, 0.0f, report), "IK report");
    LimbIk ik;
    auto& arm = ik.limbs[std::size_t(Limb::ArmR)];
    arm.enabled = true;
    arm.target[0] = report.fk_end[1][0] + 6.0f;
    arm.target[1] = report.fk_end[1][1];
    arm.target[2] = report.fk_end[1][2] + 5.0f;
    std::vector<Quat> ik_deltas;
    Skeleton lifted;
    require(apply_limb_ik(s, {}, ik_rig, ik, ik_deltas, lifted), "IK solves");
    const float zero[3]{};
    BoneTransform reached{};
    require(prop_world(lifted, ik_deltas, BoneTransform{}, hand, zero, reached), "IK prop");
    for (int a = 0; a < 3; ++a)
        require(near(reached.position[a], arm.target[a], 1e-2), "the prop follows the IK hand");
    // A clip-like pose (every bone turned) stays finite.
    std::vector<Quat> wild(s.size());
    for (std::size_t b = 0; b < s.size(); ++b) {
        const float axis[3] = {0.3f, 0.5f, 0.8f};
        wild[b] = quat_axis_angle(axis, 0.4f * float(b));
    }
    BoneTransform posed{};
    require(prop_world(s, wild, root, hand, offset, posed), "posed prop");
    for (float v : {posed.position[0], posed.position[1], posed.position[2], posed.rotation.w})
        require(std::isfinite(v), "finite");
    // A missing bone (a model without that point) never composes.
    require(!prop_world(s, {}, root, -1, offset, posed), "missing bone");
    require(!prop_world(s, {}, root, int(s.size()) + 4, offset, posed), "bone out of range");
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

int test_installed(bool dump) {
    const auto pak = pak_path();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(pak, ec)) {
        std::printf("Deadlock pak01_dir.vpk not present; skipping installed appearance checks.\n");
        return 0;
    }
    std::string error;
    const auto library = dolly::vnmclip::ClipLibrary::open(pak, &error);
    require(library != nullptr, "open pak01: " + error);
    std::size_t count = 0;
    const PresetEntry* presets = idle_presets(count);
    require(count == 56, "56 bundled characters");
    std::size_t multi = 0, groups_total = 0, errors = 0, offered = 0;
    for (std::size_t p = 0; p < count; ++p) {
        const std::string path = std::string(presets[p].model) + "_c";
        std::vector<std::uint8_t> bytes;
        require(library->read(path, bytes), "read " + path);
        MeshGroups groups;
        std::string message;
        if (!load_mesh_groups(bytes.data(), bytes.size(), groups, &message)) {
            ++errors;
            std::printf("  %s: %s\n", presets[p].slug, message.c_str());
            continue;
        }
        require(groups.valid, "valid groups");
        groups_total += groups.names.size();
        if (groups.count() > 1)
            ++multi;
        // The default mask names only groups the model has.
        require(dump || groups.default_mask == ~0ull || (groups.default_mask & ~groups.all_bits()) == 0 || groups.names.size() >= 64,
                std::string(presets[p].slug) + ": default mask within its groups");
        // The skeleton still maps every attach point a hero needs.
        ModelResource model;
        require(load_model_resource(bytes.data(), bytes.size(), model), "skeleton");
        const RigMap map = build_rig_map(model.skeleton, classify(model.skeleton));
        const auto props = hero_props_for(presets[p].model);
        for (std::size_t id : props) {
            std::size_t n = 0;
            require(attach_bone(map, hero_props(n)[id].point) >= 0,
                    std::string(presets[p].slug) + ": the prop's bone exists");
        }
        offered += props.empty() ? 0 : 1;
        if (dump) {
            std::printf("{\"slug\": \"%s\", \"model\": \"%s\", \"default\": \"0x%llx\", \"groups\": [",
                        presets[p].slug, presets[p].model,
                        static_cast<unsigned long long>(groups.default_mask));
            for (std::size_t g = 0; g < groups.names.size(); ++g)
                std::printf("%s\"%s\"", g ? ", " : "", groups.names[g].c_str());
            std::printf("], \"props\": %zu}\n", props.size());
        }
    }
    require(errors == 0, "every character's mesh groups read (" + std::to_string(errors) + " errors)");
    // Every curated hero prop path exists in this build's pak01_dir.vpk.
    std::size_t props_count = 0;
    const HeroProp* props = hero_props(props_count);
    std::size_t missing = 0;
    for (std::size_t id = 0; id < props_count; ++id) {
        if (!library->exists(props[id].model)) {
            ++missing;
            std::printf("  missing hero prop: %s\n", props[id].model);
            continue;
        }
        std::vector<std::uint8_t> bytes;
        MeshGroups groups;
        require(library->read(props[id].model, bytes) &&
                    load_mesh_groups(bytes.data(), bytes.size(), groups),
                std::string("hero prop reads: ") + props[id].model);
    }
    require(missing == 0, std::to_string(missing) + " curated hero prop paths are missing");
    if (!dump)
        std::printf("  installed: %zu characters, 0 errors, %zu with >1 mesh group, %zu groups, "
                    "%zu heroes with props, %zu/%zu hero props present\n",
                    count, multi, groups_total, offered, props_count - missing, props_count);
    require(multi >= 1, "at least one character has bodygroups");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::strcmp(argv[1], "--dump") == 0)
            return test_installed(true);
        test_mesh_rows();
        test_attach_rows();
        test_attach_bone_rows();
        test_attach_requests();
        test_attach_frames();
        test_block();
        test_labels_and_masks();
        test_spawn_mask_normalization();
        test_prop_table();
        test_transforms();
        test_follow();
        test_installed(false);
    } catch (const std::exception& e) {
        std::cerr << "rig_appearance_tests FAILED: " << e.what() << "\n";
        return 1;
    }
    std::printf("rig_appearance_tests passed (%d checks)\n", gChecks);
    return 0;
}
