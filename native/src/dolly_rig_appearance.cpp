#include "dolly_rig_appearance.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace dolly::rig {
namespace {

constexpr double kRadians = 3.14159265358979323846 / 180.0;
constexpr double kDegrees = 180.0 / 3.14159265358979323846;

bool finite3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool finite_transform(const BoneTransform& t) noexcept {
    return finite3(t.position) && std::isfinite(t.scale) && t.scale > 0.0f &&
           std::isfinite(t.rotation.x) && std::isfinite(t.rotation.y) &&
           std::isfinite(t.rotation.z) && std::isfinite(t.rotation.w) &&
           t.rotation.x * t.rotation.x + t.rotation.y * t.rotation.y +
                   t.rotation.z * t.rotation.z + t.rotation.w * t.rotation.w >
               1e-8f;
}

// Lowercase, forward slashes, no compiled "_c" suffix.
std::string model_key(std::string_view model) {
    std::string key(model);
    for (char& c : key)
        c = c == '\\' ? '/' : char(std::tolower(static_cast<unsigned char>(c)));
    if (key.rfind("models/dolly_stock/", 0) == 0)
        key.erase(7, 12);
    if (key.size() > 2 && key.compare(key.size() - 2, 2, "_c") == 0)
        key.resize(key.size() - 2);
    return key;
}

// Curated against the build-6891 pak01_dir.vpk (rig_appearance_tests checks
// every path). Offsets put each prop in the hand's grip, on the head or on
// the hip; ids are the index, so the table only ever grows at the end.
constexpr HeroProp kHeroProps[] = {
    {"models/heroes_staging/bebop/", "Hook Hand",
     "models/heroes_staging/bebop/bebop_hand_projectile.vmdl_c", AttachPoint::HandR,
     {2.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_staging/bebop/", "Sticky Bomb",
     "models/heroes_staging/bebop/bebop_sticky_bomb.vmdl_c", AttachPoint::HandL,
     {4.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/punkgoat/", "Chain", "models/heroes_wip/punkgoat/punkgoat_chain.vmdl_c",
     AttachPoint::HandL, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/punkgoat/", "Nail", "models/heroes_wip/punkgoat/punkgoat_nail.vmdl_c",
     AttachPoint::HandR, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/punkgoat/", "Bat Base",
     "models/heroes_wip/punkgoat/punkgoat_bat_base.vmdl_c", AttachPoint::HandR,
     {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_staging/astro/", "Hat", "models/heroes_staging/astro/astro_hat.vmdl_c",
     AttachPoint::Head, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_staging/chrono/", "Hourglass",
     "models/heroes_staging/chrono/chrono_hourglass.vmdl_c", AttachPoint::HandL,
     {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_staging/shiv/", "Dagger", "models/heroes_staging/shiv/shiv_dagger_model.vmdl_c",
     AttachPoint::HandL, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/chessmaster/", "Knight Shield",
     "models/heroes_wip/chessmaster/chessmaster_knightshield.vmdl_c", AttachPoint::HandL,
     {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/doorman_v2/", "Bell", "models/heroes_wip/doorman/doorman_bell.vmdl_c",
     AttachPoint::HandL, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/bookworm/", "Sword", "models/heroes_wip/bookworm/bookworm_sword.vmdl_c",
     AttachPoint::HandR, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/bookworm/", "Shield", "models/heroes_wip/bookworm/bookworm_shield.vmdl_c",
     AttachPoint::HandL, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/werewolf/", "Bottle", "models/heroes_wip/werewolf/werewolf_bottle.vmdl_c",
     AttachPoint::HandL, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/werewolf/", "Bola", "models/heroes_wip/werewolf/werewolf_bola.vmdl_c",
     AttachPoint::HandR, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/nurse/", "Ampoule", "models/heroes_wip/nurse/nurse_ampoule.vmdl_c",
     AttachPoint::HandR, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/nurse/", "Leech Jar", "models/heroes_wip/nurse/nurse_leech_jar.vmdl_c",
     AttachPoint::HandL, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/ratking/", "Pizza", "models/heroes_wip/ratking/ratking_pizza_prop.vmdl_c",
     AttachPoint::HandL, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/ratking/", "Grenade", "models/heroes_wip/ratking/ratking_grenade.vmdl_c",
     AttachPoint::HandR, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/mcginnis/", "Canister",
     "models/heroes_wip/mcginnis/healing_canister/healing_canister.vmdl_c", AttachPoint::HandL,
     {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_staging/archer/", "Arrow", "models/heroes_staging/archer/archer_arrow.vmdl_c",
     AttachPoint::HandR, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/familiar/", "Pillow", "models/heroes_wip/familiar/familiar_pillow.vmdl_c",
     AttachPoint::HandL, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"models/heroes_wip/baba/", "Pigeon", "models/heroes_wip/baba/baba_pigeon.vmdl_c",
     AttachPoint::HandL, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    // Universal props (hero ""): nobody's signature prop, offered to every
    // character through the drawer's Give Prop / Weapon list.
    {"", "Haze Dagger", "models/abilities/haze_dagger_model.vmdl_c", AttachPoint::HandL,
     {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"", "Riot Shield", "models/weapons/shieldguy/shieldguy_shield.vmdl_c", AttachPoint::HandL,
     {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"", "Frag Grenade", "models/weapons/grenade/grenade.vmdl_c", AttachPoint::HandR,
     {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"", "Vindicta Drone", "models/weapons/hornet/hornet_drone.vmdl_c", AttachPoint::Head,
     {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
    {"", "Abrams Tome", "models/heroes_staging/atlas_detective_v2/book_fx_model.vmdl_c",
     AttachPoint::HandL, {3.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f},
};

}  // namespace

std::uint64_t MeshGroups::all_bits() const noexcept {
    const std::size_t n = count();
    return n >= 64 ? ~std::uint64_t(0) : ((std::uint64_t(1) << n) - 1);
}

std::string mesh_group_label(std::string_view name) {
    std::string out;
    bool word = false;
    for (char c : name) {
        if (out.size() >= 40)
            break;
        const auto u = static_cast<unsigned char>(c);
        if (c == '_' || c == '-' || c == ' ' || c == '.') {
            if (!out.empty() && out.back() != ' ')
                out.push_back(' ');
            continue;
        }
        if (u < 0x20 || u > 0x7E)
            continue;
        out.push_back(word || !out.empty() ? char(std::tolower(u)) : char(std::toupper(u)));
        word = true;
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out.empty() ? std::string("Group") : out;
}

MeshGroupChoice parse_mesh_group(std::string_view name) {
    MeshGroupChoice out;
    const std::size_t at = name.find("_@");
    const std::size_t amp = at == std::string_view::npos ? at : name.find("_#&", at + 2);
    if (at == 0 || at == std::string_view::npos || amp == std::string_view::npos ||
        amp == at + 2 || amp - at - 2 > 3) {
        out.bodygroup = std::string(name.substr(0, 64));
        return out;
    }
    int choice = 0;
    for (std::size_t i = at + 2; i < amp; ++i) {
        const char c = name[i];
        if (c < '0' || c > '9') {
            out.bodygroup = std::string(name.substr(0, 64));
            return out;
        }
        choice = choice * 10 + (c - '0');
    }
    out.bodygroup = std::string(name.substr(0, at < 64 ? at : 64));
    out.choice = choice;
    // The choice name often repeats its bodygroup ("flame_hair_off") or ends
    // in "_choice"; the drawer shows only what tells the choices apart.
    std::string_view label = name.substr(amp + 3);
    const auto same = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size())
            return false;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(a[i])) !=
                std::tolower(static_cast<unsigned char>(b[i])))
                return false;
        return true;
    };
    const std::string_view group = name.substr(0, at);
    if (label.size() > group.size() + 1 && same(label.substr(0, group.size()), group) &&
        label[group.size()] == '_')
        label.remove_prefix(group.size() + 1);
    constexpr std::string_view kChoice = "_choice";
    if (label.size() > kChoice.size() &&
        same(label.substr(label.size() - kChoice.size()), kChoice))
        label.remove_suffix(kChoice.size());
    out.label = mesh_group_label(label);
    return out;
}

bool hidden_mesh_group(std::string_view name) noexcept {
    return name == "autodefault";
}

std::vector<Bodygroup> bodygroups(const MeshGroups& groups) {
    std::vector<Bodygroup> out;
    std::vector<std::string> keys;
    std::vector<std::vector<std::pair<int, std::size_t>>> picks;
    std::vector<std::vector<std::string>> labels;
    for (std::size_t i = 0; i < groups.count(); ++i) {
        if (hidden_mesh_group(groups.names[i]))
            continue;
        MeshGroupChoice parsed = parse_mesh_group(groups.names[i]);
        std::size_t slot = keys.size();
        if (parsed.choice >= 0) {
            for (std::size_t k = 0; k < keys.size(); ++k) {
                if (keys[k] == parsed.bodygroup && picks[k][0].first >= 0) {
                    slot = k;
                    break;
                }
            }
        }
        if (slot == keys.size()) {
            keys.push_back(parsed.bodygroup);
            picks.emplace_back();
            labels.emplace_back();
        }
        picks[slot].emplace_back(parsed.choice, i);
        labels[slot].push_back(parsed.label);
    }
    for (std::size_t k = 0; k < keys.size(); ++k) {
        // Choice order, stable for equal indices.
        std::vector<std::size_t> order(picks[k].size());
        for (std::size_t i = 0; i < order.size(); ++i)
            order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            return picks[k][a].first < picks[k][b].first;
        });
        Bodygroup body;
        body.label = mesh_group_label(keys[k]);
        for (std::size_t i : order) {
            body.groups.push_back(picks[k][i].second);
            body.choices.push_back(labels[k][i].empty() ? body.label : labels[k][i]);
        }
        out.push_back(std::move(body));
    }
    return out;
}

std::uint64_t with_bodygroup_choice(std::uint64_t mask, const Bodygroup& body,
                                    std::size_t pick) noexcept {
    if (pick >= body.groups.size())
        return mask;
    for (std::size_t i = 0; i < body.groups.size(); ++i)
        mask = with_mesh_group(mask, body.groups[i], i == pick);
    return mask;
}

int bodygroup_current(std::uint64_t mask, const Bodygroup& body) noexcept {
    for (std::size_t c = 0; c < body.groups.size(); ++c)
        if (body.groups[c] < kMaxMeshGroups && ((mask >> body.groups[c]) & 1u))
            return int(c);
    return -1;
}

std::uint64_t spawn_mesh_default(bool spawn_valid, std::uint64_t spawn,
                                 const MeshGroups* groups) noexcept {
    if (spawn_valid && spawn != ~std::uint64_t(0))
        return groups ? (spawn & groups->all_bits()) : spawn;
    return groups ? groups->default_mask : ~std::uint64_t(0);
}

std::uint64_t with_mesh_group(std::uint64_t mask, std::size_t index, bool shown) noexcept {
    if (index >= kMaxMeshGroups)
        return mask;
    const std::uint64_t bit = std::uint64_t(1) << index;
    return shown ? (mask | bit) : (mask & ~bit);
}

const HeroProp* hero_props(std::size_t& count) noexcept {
    count = std::size(kHeroProps);
    return kHeroProps;
}

std::vector<std::size_t> hero_props_for(std::string_view model) {
    std::vector<std::size_t> out;
    if (model.empty())
        return out;
    const std::string key = model_key(model);
    for (std::size_t id = 0; id < std::size(kHeroProps); ++id) {
        const std::size_t length = std::strlen(kHeroProps[id].hero);
        if (length > 0 && key.size() > length && key.compare(0, length, kHeroProps[id].hero) == 0 &&
            model_key(kHeroProps[id].model) != key)
            out.push_back(id);
    }
    return out;
}

bool hero_prop_holdable(std::size_t id, std::string_view model) noexcept {
    if (id >= std::size(kHeroProps) || model.empty())
        return false;
    try {
        return model_key(model) != model_key(kHeroProps[id].model);
    } catch (...) {
        return false;
    }
}

bool hero_prop_model(std::size_t id, std::string_view model) noexcept {
    if (id >= std::size(kHeroProps) || model.empty())
        return false;
    try {
        return model_key(model) == model_key(kHeroProps[id].model);
    } catch (...) {
        return false;
    }
}

int attach_bone(const RigMap& map, AttachPoint point) noexcept {
    switch (point) {
    case AttachPoint::HandR:
        return map.hand[1] >= 0 ? map.hand[1] : map.arm_lower[1];
    case AttachPoint::HandL:
        return map.hand[0] >= 0 ? map.hand[0] : map.arm_lower[0];
    case AttachPoint::Head:
        return map.head >= 0 ? map.head : (map.neck.empty() ? -1 : map.neck.back());
    case AttachPoint::Pelvis:
        return map.pelvis >= 0 ? map.pelvis : (map.spine.empty() ? -1 : map.spine.front());
    case AttachPoint::Chest:
        return map.spine.empty() ? map.pelvis : map.spine.back();
    default:
        return -1;
    }
}

bool local_transform(const float position[3], const float angles[3], float scale,
                     BoneTransform& out) noexcept {
    if (!position || !angles || !finite3(position) || !finite3(angles) || !std::isfinite(scale) ||
        !(scale > 0.0f))
        return false;
    // Source: yaw about Z, then pitch about Y, then roll about X (column basis
    // [forward | left | up]), exactly what scene_sandbox::build_transform writes.
    const double cy = std::cos(double(angles[1]) * kRadians * 0.5);
    const double sy = std::sin(double(angles[1]) * kRadians * 0.5);
    const double cp = std::cos(double(angles[0]) * kRadians * 0.5);
    const double sp = std::sin(double(angles[0]) * kRadians * 0.5);
    const double cr = std::cos(double(angles[2]) * kRadians * 0.5);
    const double sr = std::sin(double(angles[2]) * kRadians * 0.5);
    // q = qz(yaw) * qy(pitch) * qx(roll)
    BoneTransform t{};
    t.rotation.w = float(cy * cp * cr + sy * sp * sr);
    t.rotation.x = float(cy * cp * sr - sy * sp * cr);
    t.rotation.y = float(cy * sp * cr + sy * cp * sr);
    t.rotation.z = float(sy * cp * cr - cy * sp * sr);
    t.rotation = quat_normalize(t.rotation);
    for (int i = 0; i < 3; ++i)
        t.position[i] = position[i];
    t.scale = scale;
    out = t;
    return true;
}

void source_angles(const Quat& rotation, float out[3]) noexcept {
    const Matrix3x4 m = to_matrix(BoneTransform{{0, 0, 0}, 1.0f, rotation});
    const double fx = m.m[0][0], fy = m.m[1][0], fz = m.m[2][0];
    const double lz = m.m[2][1], uz = m.m[2][2];
    const double xy = std::sqrt(fx * fx + fy * fy);
    double pitch = std::atan2(-fz, xy), yaw = 0.0, roll = 0.0;
    if (xy > 1e-3) {
        yaw = std::atan2(fy, fx);
        roll = std::atan2(lz, uz);
    } else {
        // Looking straight up or down: fold the roll into the yaw.
        yaw = std::atan2(-double(m.m[0][1]), double(m.m[1][1]));
    }
    out[0] = float(pitch * kDegrees);
    out[1] = float(yaw * kDegrees);
    out[2] = float(roll * kDegrees);
}

bool attached_world(const BoneTransform& frame, const float position[3], const float angles[3],
                    float scale, BoneTransform& out) noexcept {
    BoneTransform local{};
    if (!finite_transform(frame) || !local_transform(position, angles, scale, local))
        return false;
    BoneTransform f = frame;
    f.rotation = quat_normalize(f.rotation);
    const BoneTransform world = concat(f, local);
    if (!finite_transform(world))
        return false;
    out = world;
    return true;
}

bool attached_local_position(const BoneTransform& frame, const double world[3],
                             float out[3]) noexcept {
    if (!finite_transform(frame) || !world || !std::isfinite(world[0]) ||
        !std::isfinite(world[1]) || !std::isfinite(world[2]))
        return false;
    const Quat inverse = quat_conjugate(quat_normalize(frame.rotation));
    const float delta[3] = {float(world[0] - double(frame.position[0])),
                            float(world[1] - double(frame.position[1])),
                            float(world[2] - double(frame.position[2]))};
    float local[3]{};
    quat_rotate(inverse, delta, local);
    for (int i = 0; i < 3; ++i) {
        local[i] /= frame.scale;
        if (!std::isfinite(local[i]))
            return false;
    }
    std::memcpy(out, local, sizeof(local));
    return true;
}

bool attached_local_angles(const BoneTransform& frame, const float world_angles[3],
                           float out[3]) noexcept {
    BoneTransform world{};
    const float zero[3]{};
    if (!finite_transform(frame) || !local_transform(zero, world_angles, 1.0f, world))
        return false;
    const Quat local =
        quat_normalize(quat_multiply(quat_conjugate(quat_normalize(frame.rotation)), world.rotation));
    source_angles(local, out);
    return finite3(out);
}

int find_bone_key(const std::vector<std::string>& names, std::uint32_t key) noexcept {
    if (!is_bone_key(key))
        return -1;
    for (std::size_t bone = 0; bone < names.size(); ++bone)
        if (!names[bone].empty() && bone_key(names[bone]) == key)
            return int(bone);
    return -1;
}

bool resolve_attach_frame(const PropAttach& attach, const std::vector<std::string>& names,
                          const std::vector<BoneTransform>& bone_frames,
                          const BoneTransform* sockets, std::uint32_t socket_valid,
                          BoneTransform& out) noexcept {
    if (!attach.active())
        return false;
    BoneTransform frame{};
    if (attach.bone) {
        const int bone = find_bone_key(names, attach.bone);
        if (bone < 0 || std::size_t(bone) >= bone_frames.size())
            return false;
        frame = bone_frames[std::size_t(bone)];
    } else {
        const auto point = std::size_t(attach.point);
        if (!sockets || point >= kAttachPointCount || !(socket_valid & (1u << point)))
            return false;
        frame = sockets[point];
    }
    if (!finite_transform(frame) || !(frame.scale > 1e-6f))
        return false;
    frame.rotation = quat_normalize(frame.rotation);
    out = frame;
    return true;
}

bool attached_pose_to_world(const BoneTransform& frame, const double local[7],
                            double world[7]) noexcept {
    if (!local || !world)
        return false;
    const float position[3] = {float(local[0]), float(local[1]), float(local[2])};
    const float angles[3] = {float(local[3]), float(local[4]), float(local[5])};
    BoneTransform out{};
    if (!attached_world(frame, position, angles, float(local[6]), out))
        return false;
    float turned[3]{};
    source_angles(out.rotation, turned);
    if (!finite3(turned))
        return false;
    for (int axis = 0; axis < 3; ++axis) {
        world[axis] = out.position[axis];
        world[axis + 3] = turned[axis];
    }
    world[6] = out.scale;
    return true;
}

bool attached_pose_to_local(const BoneTransform& frame, const double world[7], double local[7],
                            double scale_min, double scale_max) noexcept {
    if (!world || !local || !std::isfinite(world[6]) || !(world[6] > 0.0) ||
        !(scale_min > 0.0) || !(scale_max >= scale_min))
        return false;
    float position[3]{}, angles[3]{};
    const float turned[3] = {float(world[3]), float(world[4]), float(world[5])};
    if (!attached_local_position(frame, world, position) ||
        !attached_local_angles(frame, turned, angles) || !(frame.scale > 1e-6f))
        return false;
    for (int axis = 0; axis < 3; ++axis) {
        local[axis] = position[axis];
        local[axis + 3] = angles[axis];
    }
    local[6] = std::clamp(world[6] / double(frame.scale), scale_min, scale_max);
    return true;
}

}  // namespace dolly::rig
