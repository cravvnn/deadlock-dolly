#include "dolly_rig_pose.hpp"

#include "dolly_rig_presets_generated.hpp"
#include "dolly_source_axes.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dolly::rig {
namespace {

constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

bool finite(float value) noexcept { return std::isfinite(value); }

char lower(char c) noexcept { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; }

bool numeric(std::string_view text) noexcept {
    if (text.empty())
        return false;
    for (char c : text)
        if (c < '0' || c > '9')
            return false;
    return true;
}

int to_int(std::string_view text) noexcept {
    int value = 0;
    for (char c : text) {
        value = value * 10 + (c - '0');
        if (value > 1000)
            return 1000;
    }
    return value;
}

struct Tokens {
    std::array<std::string, 12> items;
    std::size_t count = 0;
    bool has(std::string_view word) const noexcept {
        for (std::size_t i = 0; i < count; ++i)
            if (items[i] == word)
                return true;
        return false;
    }
    bool contains(std::string_view part) const noexcept {
        for (std::size_t i = 0; i < count; ++i)
            if (items[i].find(part) != std::string::npos)
                return true;
        return false;
    }
};

Tokens tokenize(std::string_view name) {
    Tokens tokens;
    std::string current;
    auto flush = [&] {
        if (!current.empty() && tokens.count < tokens.items.size())
            tokens.items[tokens.count++] = current;
        current.clear();
    };
    for (char c : name) {
        if (c == '_' || c == '.' || c == '-' || c == ' ')
            flush();
        else
            current.push_back(lower(c));
    }
    flush();
    return tokens;
}

bool any_of(std::string_view value, std::initializer_list<std::string_view> words) noexcept {
    for (auto word : words)
        if (value == word)
            return true;
    return false;
}

Region limb_region(Role role, Side side) noexcept {
    const bool arm = role == Role::ArmUpper || role == Role::ArmLower || role == Role::Hand;
    const bool leg = role == Role::LegUpper || role == Role::LegLower || role == Role::Ankle ||
                     role == Role::Ball;
    if (arm)
        return side == Side::Left ? Region::LeftArm
                                  : side == Side::Right ? Region::RightArm : Region::Other;
    if (leg)
        return side == Side::Left ? Region::LeftLeg
                                  : side == Side::Right ? Region::RightLeg : Region::Other;
    return Region::Other;
}

Region named_region(const Tokens& tokens, Side side) noexcept {
    static constexpr std::string_view kFace[] = {
        "eye",     "eyes",      "jaw",     "jawbone", "jawline", "lip",      "lips",    "brow",
        "cheek",   "cheekbone", "nose",    "nostril", "tongue",  "teeth",    "ear",     "chin",
        "mouth",   "lid",       "squint",  "forehead", "temple", "philtrum", "nasolabial",
        "glasses", "aboveeye",  "nosebridge", "throat", "face"};
    static constexpr std::string_view kAppendage[] = {"wing", "wings", "tail", "hair",
                                                      "braid", "ponytail"};
    for (std::size_t i = 0; i < tokens.count; ++i)
        for (auto word : kAppendage)
            if (tokens.items[i] == word)
                return Region::Extras;
    for (std::size_t i = 0; i < tokens.count; ++i)
        for (auto word : kFace)
            if (tokens.items[i] == word)
                return Region::Head;
    if (tokens.has("finger") || tokens.has("thumb") || tokens.has("elbow") ||
        tokens.has("scapula") || tokens.has("wrist"))
        return side == Side::Left ? Region::LeftArm
                                  : side == Side::Right ? Region::RightArm : Region::Count;
    if (tokens.has("knee") || tokens.has("toe") || tokens.has("heel"))
        return side == Side::Left ? Region::LeftLeg
                                  : side == Side::Right ? Region::RightLeg : Region::Count;
    return Region::Count;
}

Role role_of(std::string_view base) noexcept {
    if (any_of(base, {"pelvis", "hips", "hip"}))
        return Role::Pelvis;
    if (base == "spine" || base == "body")
        return Role::Spine;
    if (base == "neck")
        return Role::Neck;
    if (base == "head")
        return Role::Head;
    if (any_of(base, {"clavicle", "clav", "collar"}))
        return Role::Clavicle;
    if (any_of(base, {"arm_upper", "upperarm", "upper_arm"}))
        return Role::ArmUpper;
    if (any_of(base, {"arm_lower", "lowerarm", "lower_arm", "forearm"}))
        return Role::ArmLower;
    if (base == "hand")
        return Role::Hand;
    if (any_of(base, {"leg_upper", "thigh", "upperleg", "upper_leg"}))
        return Role::LegUpper;
    if (any_of(base, {"leg_lower", "calf", "shin", "lowerleg", "lower_leg"}))
        return Role::LegLower;
    if (any_of(base, {"ankle", "foot"}))
        return Role::Ankle;
    if (any_of(base, {"ball", "toe"}))
        return Role::Ball;
    return Role::None;
}

bool companion_prefix(std::string_view prefix) noexcept {
    if (any_of(prefix, {"rider", "darm", "cat", "frog", "pidge", "pigeon", "owl"}))
        return true;
    return prefix.size() > 6 && prefix.substr(0, 6) == "minion" && numeric(prefix.substr(6));
}

bool torso_word(const Tokens& tokens) noexcept {
    for (std::size_t i = 0; i < tokens.count; ++i)
        if (any_of(tokens.items[i], {"pect", "pec", "pecs", "pectoral", "breast", "breasts",
                                     "belly", "stomach", "abs", "butt", "buttock", "glute",
                                     "glutes", "rib", "ribs", "chest", "scap", "scapbase",
                                     "spine", "pelvis"}))
            return true;
    return false;
}

bool soft_helper(const Tokens& tokens, std::string_view name) noexcept {
    if (name.empty() || name[0] == '$' || tokens.has("iktarget") || tokens.has("offset") ||
        tokens.has("fx") || tokens.has("attachworld") || tokens.contains("hier") ||
        tokens.contains("muzzle") || tokens.contains("aimat") || tokens.contains("aimup") ||
        (tokens.count && tokens.items[0] == "root"))
        return false;
    return tokens.has("end") || tokens.has("jnt");
}

int prefix_rank(std::string_view prefix) noexcept {
    if (any_of(prefix, {"baba", "up", "front"}))
        return 1;
    if (any_of(prefix, {"mid", "lo", "rider", "back"}))
        return 2;
    if (any_of(prefix, {"pidge", "pigeon"}))
        return -1;
    return 0;
}

}

Quat quat_multiply(const Quat& a, const Quat& b) noexcept {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

Quat quat_normalize(const Quat& q) noexcept {
    const float length = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(length > 1e-8f) || !finite(length))
        return Quat{};
    return {q.x / length, q.y / length, q.z / length, q.w / length};
}

Quat quat_conjugate(const Quat& q) noexcept { return {-q.x, -q.y, -q.z, q.w}; }

Quat quat_axis_angle(const float axis[3], float radians) noexcept {
    const float length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (!(length > 1e-8f) || !finite(radians))
        return Quat{};
    const float s = std::sin(radians * 0.5f) / length;
    return {axis[0] * s, axis[1] * s, axis[2] * s, std::cos(radians * 0.5f)};
}

Quat angles_quat(const BoneAngles& angles) noexcept {
    static constexpr float kX[3] = {1, 0, 0}, kY[3] = {0, 1, 0}, kZ[3] = {0, 0, 1};
    const Quat roll = quat_axis_angle(kX, angles.roll * kDegToRad);
    const Quat pitch = quat_axis_angle(kY, angles.pitch * kDegToRad);
    const Quat yaw = quat_axis_angle(kZ, angles.yaw * kDegToRad);
    return quat_normalize(quat_multiply(yaw, quat_multiply(pitch, roll)));
}

void quat_rotate(const Quat& q, const float in[3], float out[3]) noexcept {
    const float ux = q.x, uy = q.y, uz = q.z;
    const float tx = 2.0f * (uy * in[2] - uz * in[1]);
    const float ty = 2.0f * (uz * in[0] - ux * in[2]);
    const float tz = 2.0f * (ux * in[1] - uy * in[0]);
    const float r0 = in[0] + q.w * tx + (uy * tz - uz * ty);
    const float r1 = in[1] + q.w * ty + (uz * tx - ux * tz);
    const float r2 = in[2] + q.w * tz + (ux * ty - uy * tx);
    out[0] = r0;
    out[1] = r1;
    out[2] = r2;
}

BoneTransform concat(const BoneTransform& parent, const BoneTransform& child) noexcept {
    BoneTransform out{};
    const float scaled[3] = {child.position[0] * parent.scale, child.position[1] * parent.scale,
                             child.position[2] * parent.scale};
    float rotated[3]{};
    quat_rotate(parent.rotation, scaled, rotated);
    for (int i = 0; i < 3; ++i)
        out.position[i] = parent.position[i] + rotated[i];
    out.scale = parent.scale * child.scale;
    out.rotation = quat_normalize(quat_multiply(parent.rotation, child.rotation));
    return out;
}

Matrix3x4 to_matrix(const BoneTransform& transform) noexcept {
    const Quat q = quat_normalize(transform.rotation);
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    const float r[3][3] = {{1 - 2 * (yy + zz), 2 * (xy - wz), 2 * (xz + wy)},
                           {2 * (xy + wz), 1 - 2 * (xx + zz), 2 * (yz - wx)},
                           {2 * (xz - wy), 2 * (yz + wx), 1 - 2 * (xx + yy)}};
    Matrix3x4 out{};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col)
            out.m[row][col] = r[row][col] * transform.scale;
        out.m[row][3] = transform.position[row];
    }
    return out;
}

bool valid_skeleton(const Skeleton& skeleton) noexcept {
    const std::size_t count = skeleton.names.size();
    if (count == 0 || count > kMaxBones || skeleton.parents.size() != count ||
        skeleton.bind_local.size() != count)
        return false;
    for (std::size_t i = 0; i < count; ++i) {
        const auto parent = skeleton.parents[i];
        if (parent < -1 || parent >= std::int16_t(i))
            return false;
        const auto& name = skeleton.names[i];
        if (name.empty() || name.size() > kMaxBoneName)
            return false;
        const auto& bind = skeleton.bind_local[i];
        const Quat& q = bind.rotation;
        for (float value : {bind.position[0], bind.position[1], bind.position[2], bind.scale, q.x,
                            q.y, q.z, q.w})
            if (!finite(value))
                return false;
        if (!(bind.scale > 1e-4f) || bind.scale > 1e4f)
            return false;
        const float norm = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
        if (norm < 0.5f || norm > 1.5f)
            return false;
    }
    return true;
}

int bone_move_target(const BoneClass& cls, std::string_view name) noexcept {
    const auto same = [&](std::string_view word) {
        if (name.size() != word.size())
            return false;
        for (std::size_t i = 0; i < name.size(); ++i) {
            const char c = name[i] >= 'A' && name[i] <= 'Z' ? char(name[i] - 'A' + 'a') : name[i];
            if (c != word[i])
                return false;
        }
        return true;
    };
    if (cls.role == Role::Pelvis || same("pelvis") || same("root_motion"))
        return kBoneMovePelvis;
    if (cls.side == Side::Center || cls.helper)
        return kBoneMoveNone;
    const bool left = cls.side == Side::Left;
    switch (cls.role) {
    case Role::ArmUpper:
    case Role::ArmLower:
    case Role::Hand:
        return int(left ? Limb::ArmL : Limb::ArmR);
    case Role::LegUpper:
    case Role::LegLower:
    case Role::Ankle:
    case Role::Ball:
        return int(left ? Limb::LegL : Limb::LegR);
    default:
        return kBoneMoveNone;
    }
}

BoneClass classify_name(std::string_view name) noexcept {
    BoneClass result{};
    Tokens tokens;
    try {
        tokens = tokenize(name);
    } catch (...) {
        return result;
    }
    if (!tokens.count)
        return result;
    for (std::size_t i = 0; i < tokens.count; ++i) {
        if (tokens.items[i] == "l" || tokens.items[i] == "left")
            result.side = Side::Left;
        else if (tokens.items[i] == "r" || tokens.items[i] == "right")
            result.side = Side::Right;
    }
    const std::string& first = tokens.items[0];
    result.helper = (!name.empty() && name[0] == '$') || tokens.has("iktarget") ||
                    tokens.has("offset") || tokens.has("jnt") || tokens.has("fx") ||
                    tokens.has("end") || tokens.has("attachworld") || tokens.contains("hier") ||
                    tokens.contains("muzzle") || tokens.contains("aimat") ||
                    tokens.contains("aimup") || (first == "root" && tokens.count >= 1 &&
                                                 (tokens.count == 1 || tokens.has("motion")));
    // Core role: every token except the side marker and one trailing chain
    // number must belong to the role name.
    std::string base;
    int chain = 0;
    bool extra = false;
    for (std::size_t i = 0; i < tokens.count; ++i) {
        const std::string& token = tokens.items[i];
        if (token == "l" || token == "r" || token == "left" || token == "right")
            continue;
        if (numeric(token) && i + 1 >= tokens.count - (result.side != Side::Center ? 1 : 0)) {
            chain = to_int(token);
            continue;
        }
        if (numeric(token)) {
            extra = true;
            continue;
        }
        if (!base.empty())
            base.push_back('_');
        base += token;
    }
    if (prefix_rank(first) < 0) {
        result.region = result.helper ? Region::Other : Region::Extras;
        return result;
    }
    if (!extra && !result.helper) {
        Role role = role_of(base);
        int rank = 0;
        if (role == Role::None) {
            const auto cut = base.find('_');
            if (cut != std::string::npos) {
                const int prefixed = prefix_rank(std::string_view(base).substr(0, cut));
                if (prefixed > 0) {
                    role = role_of(std::string_view(base).substr(cut + 1));
                    rank = role == Role::None ? 0 : prefixed;
                }
            }
        }
        result.rank = std::uint8_t(rank);
        const bool sided = role == Role::Clavicle || role == Role::ArmUpper ||
                           role == Role::ArmLower || role == Role::Hand ||
                           role == Role::LegUpper || role == Role::LegLower ||
                           role == Role::Ankle || role == Role::Ball;
        if (sided && result.side == Side::Center) {
            role = Role::None;
            result.rank = 0;
        }
        result.role = role;
        result.chain = chain;
    }
    if (result.helper) {
        result.region = Region::Other;
        return result;
    }
    if (tokens.count >= 2 && companion_prefix(first)) {
        result.region = Region::Extras;
        return result;
    }
    switch (result.role) {
    case Role::Pelvis:
    case Role::Spine:
        result.region = Region::Torso;
        return result;
    case Role::Clavicle:
        result.region = result.side == Side::Left ? Region::LeftArm : Region::RightArm;
        return result;
    case Role::Neck:
    case Role::Head:
        result.region = Region::Head;
        return result;
    case Role::None:
        break;
    default:
        result.region = limb_region(result.role, result.side);
        return result;
    }
    if (tokens.count >= 2) {
        const std::string pair = tokens.items[0] + "_" + tokens.items[1];
        Role limb = Role::None;
        if (pair == "arm_upper" || pair == "arm_lower")
            limb = Role::ArmUpper;
        else if (pair == "leg_upper" || pair == "leg_lower")
            limb = Role::LegUpper;
        if (limb != Role::None && result.side != Side::Center) {
            result.region = limb_region(limb, result.side);
            return result;
        }
    }
    if (tokens.items[0] == "spine" || tokens.items[0] == "pelvis") {
        result.region = Region::Torso;
        return result;
    }
    if (tokens.items[0] == "neck" || tokens.items[0] == "head") {
        result.region = Region::Head;
        return result;
    }
    result.region = named_region(tokens, result.side);
    return result;
}

std::vector<BoneClass> classify(const Skeleton& skeleton) {
    const std::size_t count = skeleton.names.size();
    std::vector<BoneClass> classes(count);
    const auto parent_of = [&skeleton](std::size_t i) {
        const int parent = i < skeleton.parents.size() ? skeleton.parents[i] : -1;
        return parent >= 0 && std::size_t(parent) < i ? parent : -1;
    };
    for (std::size_t i = 0; i < count; ++i)
        classes[i] = classify_name(skeleton.names[i]);
    std::vector<char> real_child(count, 0);
    for (std::size_t i = count; i-- > 0;) {
        if (classes[i].helper && real_child[i]) {
            Tokens tokens;
            try {
                tokens = tokenize(skeleton.names[i]);
            } catch (...) {
                tokens = {};
            }
            if (tokens.count && soft_helper(tokens, skeleton.names[i])) {
                BoneClass real = classes[i];
                real.helper = false;
                real.region = named_region(tokens, real.side);
                if (tokens.items[0] == "spine" || tokens.items[0] == "pelvis")
                    real.region = Region::Torso;
                else if (tokens.items[0] == "neck" || tokens.items[0] == "head")
                    real.region = Region::Head;
                classes[i] = real;
            }
        }
        if (!classes[i].helper) {
            const int parent = parent_of(i);
            if (parent >= 0)
                real_child[std::size_t(parent)] = 1;
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (classes[i].region != Region::Count)
            continue;
        // Inherit from the nearest real (non-helper) ancestor: a lapel under
        // a hierarchy offset belongs to the chest it rides.
        int at = parent_of(i);
        while (at >= 0 && classes[std::size_t(at)].helper)
            at = parent_of(std::size_t(at));
        const Region inherited = at >= 0 ? classes[std::size_t(at)].region : Region::Other;
        if (classes[i].side == Side::Center && at >= 0)
            classes[i].side = classes[std::size_t(at)].side;
        bool body = false;
        try {
            body = torso_word(tokenize(skeleton.names[i]));
        } catch (...) {
        }
        if (inherited == Region::Torso)
            classes[i].region = body ? Region::Torso : Region::Extras;
        else if (inherited == Region::Other || inherited == Region::Count)
            classes[i].region = Region::Extras;
        else
            classes[i].region = inherited;
    }
    return classes;
}

bool RigMap::riggable() const noexcept {
    const bool body = head >= 0 || !spine.empty();
    const bool limb = arm_upper[0] >= 0 || arm_upper[1] >= 0 || leg_upper[0] >= 0 ||
                      leg_upper[1] >= 0;
    return body && limb;
}

namespace {

int steps_up(const Skeleton& skeleton, int bone, int ancestor) noexcept {
    if (bone < 0 || ancestor < 0)
        return -1;
    int at = bone;
    for (int steps = 0; steps <= int(kMaxBones); ++steps) {
        if (at < 0 || std::size_t(at) >= skeleton.parents.size())
            return -1;
        if (at == ancestor && steps > 0)
            return steps;
        at = skeleton.parents[std::size_t(at)];
    }
    return -1;
}

}

RigMap build_rig_map(const Skeleton& skeleton, const std::vector<BoneClass>& classes) {
    RigMap map;
    const std::size_t count = std::min(skeleton.names.size(), classes.size());
    const auto best = [&](Role role, Side side, int below, int above) {
        int pick = -1, pick_steps = 0, pick_rank = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const BoneClass& c = classes[i];
            if (c.role != role || c.side != side)
                continue;
            int steps = below >= 0 ? steps_up(skeleton, int(i), below) : -1;
            if (above >= 0 && steps < 0)
                steps = steps_up(skeleton, above, int(i));
            const bool linked = steps > 0;
            const bool pick_linked = pick_steps > 0;
            bool better = pick < 0;
            if (!better && linked != pick_linked)
                better = linked;
            else if (!better && linked && steps != pick_steps)
                better = steps < pick_steps;
            else if (!better && c.rank != pick_rank)
                better = c.rank < pick_rank;
            if (better) {
                pick = int(i);
                pick_steps = linked ? steps : 0;
                pick_rank = c.rank;
            }
        }
        return pick;
    };
    const auto center = [&](Role role) { return best(role, Side::Center, -1, -1); };
    map.pelvis = center(Role::Pelvis);
    map.head = center(Role::Head);
    const auto chain_of = [&](Role role, std::vector<int>& out) {
        int rank = 256;
        for (std::size_t i = 0; i < count; ++i)
            if (classes[i].role == role)
                rank = std::min(rank, int(classes[i].rank));
        std::vector<std::pair<int, int>> bones;
        for (std::size_t i = 0; i < count; ++i)
            if (classes[i].role == role && classes[i].rank == rank)
                bones.emplace_back(classes[i].chain, int(i));
        std::sort(bones.begin(), bones.end());
        for (const auto& entry : bones)
            out.push_back(entry.second);
    };
    chain_of(Role::Spine, map.spine);
    chain_of(Role::Neck, map.neck);
    for (int s = 0; s < 2; ++s) {
        const Side side = s == 0 ? Side::Left : Side::Right;
        map.arm_upper[s] = best(Role::ArmUpper, side, -1, -1);
        map.clavicle[s] = best(Role::Clavicle, side, -1, map.arm_upper[s]);
        map.arm_lower[s] = best(Role::ArmLower, side, map.arm_upper[s], -1);
        map.hand[s] = best(Role::Hand, side, map.arm_lower[s], -1);
        map.leg_upper[s] = best(Role::LegUpper, side, -1, -1);
        map.leg_lower[s] = best(Role::LegLower, side, map.leg_upper[s], -1);
        map.ankle[s] = best(Role::Ankle, side, map.leg_lower[s], -1);
        map.ball[s] = best(Role::Ball, side, map.ankle[s], -1);
    }
    return map;
}

std::uint32_t control_mask(const RigMap& map) noexcept {
    std::uint32_t mask = 0;
    const auto set = [&mask](Control control, bool on) {
        if (on)
            mask |= 1u << std::uint32_t(control);
    };
    const bool head = map.head >= 0 || !map.neck.empty();
    set(Control::HeadPitch, head);
    set(Control::HeadYaw, head);
    set(Control::HeadRoll, head);
    set(Control::SpineBend, !map.spine.empty());
    set(Control::SpineTwist, !map.spine.empty());
    set(Control::SpineLean, !map.spine.empty());
    set(Control::ArmRaiseL, map.arm_upper[0] >= 0);
    set(Control::ArmSwingL, map.arm_upper[0] >= 0);
    set(Control::ArmRaiseR, map.arm_upper[1] >= 0);
    set(Control::ArmSwingR, map.arm_upper[1] >= 0);
    set(Control::ElbowL, map.arm_lower[0] >= 0);
    set(Control::ElbowR, map.arm_lower[1] >= 0);
    set(Control::LegStrideL, map.leg_upper[0] >= 0);
    set(Control::LegStrideR, map.leg_upper[1] >= 0);
    set(Control::KneeL, map.leg_lower[0] >= 0);
    set(Control::KneeR, map.leg_lower[1] >= 0);
    return mask;
}

const ControlInfo& control_info(Control control) noexcept {
    static constexpr ControlInfo kInfo[kControlCount] = {
        {"head_pitch", "Head pitch", -60.0f, 60.0f},
        {"head_yaw", "Head yaw", -80.0f, 80.0f},
        {"spine_bend", "Spine bend", -45.0f, 60.0f},
        {"spine_twist", "Spine twist", -60.0f, 60.0f},
        {"arm_l_raise", "L arm raise", -30.0f, 160.0f},
        {"arm_l_swing", "L arm swing", -80.0f, 170.0f},
        {"arm_r_raise", "R arm raise", -30.0f, 160.0f},
        {"arm_r_swing", "R arm swing", -80.0f, 170.0f},
        {"elbow_l", "L elbow bend", 0.0f, 150.0f},
        {"elbow_r", "R elbow bend", 0.0f, 150.0f},
        {"leg_l_stride", "L leg stride", -60.0f, 100.0f},
        {"leg_r_stride", "R leg stride", -60.0f, 100.0f},
        {"knee_l", "L knee bend", 0.0f, 150.0f},
        {"knee_r", "R knee bend", 0.0f, 150.0f},
        {"head_roll", "Head roll", -45.0f, 45.0f},
        {"spine_lean", "Spine lean", -35.0f, 35.0f},
    };
    const std::size_t index = std::size_t(control);
    return kInfo[index < kControlCount ? index : 0];
}

float clamp_control(Control control, float degrees) noexcept {
    const ControlInfo& info = control_info(control);
    if (!finite(degrees))
        return 0.0f;
    return std::clamp(degrees, info.min_deg, info.max_deg);
}

std::uint32_t bone_key(std::string_view name) noexcept {
    std::uint32_t hash = 2166136261u;
    for (char c : name) {
        hash ^= std::uint8_t(lower(c));
        hash *= 16777619u;
    }
    return hash | kBoneKeyBit;
}

bool Pose::root_active() const noexcept {
    for (int axis = 0; axis < 3; ++axis)
        if (root_pos[std::size_t(axis)] != 0.0f || root_rot[std::size_t(axis)] != 0.0f)
            return true;
    return false;
}

bool Pose::edited() const noexcept {
    for (float value : controls)
        if (value != 0.0f)
            return true;
    return !bones.empty() || !details_default() || root_active();
}

bool Pose::empty() const noexcept {
    return preset == Preset::Bind && !edited() && !clip.active() && cloth.is_default() &&
           !ik.active() && !ik.stretch && !mesh.active && !attach.active() && !look_aim.active();
}

bool encode_root_row(const std::array<float, 3>& value, float limit, float out[3]) noexcept {
    bool any = false;
    for (int axis = 0; axis < 3; ++axis) {
        const float v = value[std::size_t(axis)];
        if (!finite(v) || std::abs(v) > limit)
            return false;
        any |= v != 0.0f;
    }
    if (!any)
        return false;
    for (int axis = 0; axis < 3; ++axis)
        out[axis] = value[std::size_t(axis)];
    return true;
}

bool decode_root_row(const float value[3], float limit, std::array<float, 3>& out) noexcept {
    std::array<float, 3> decoded{};
    bool any = false;
    for (int axis = 0; axis < 3; ++axis) {
        if (!finite(value[axis]) || std::abs(value[axis]) > limit)
            return false;
        decoded[std::size_t(axis)] = value[axis] + 0.0f;
        any |= value[axis] != 0.0f;
    }
    if (!any)
        return false;
    out = decoded;
    return true;
}

BoneTransform root_transform(const Pose& pose) noexcept {
    BoneTransform out{};
    out.rotation = {0.0f, 0.0f, 0.0f, 1.0f};
    out.scale = 1.0f;
    if (!pose.root_active())
        return out;
    for (int axis = 0; axis < 3; ++axis)
        out.position[axis] = pose.root_pos[std::size_t(axis)];
    out.rotation = quat_normalize(
        angles_quat({pose.root_rot[0], pose.root_rot[1], pose.root_rot[2]}));
    return out;
}

bool shows_bind(const Pose* pose) noexcept { return !pose || pose->bind_preview(); }

BoneTransform posed_root(const BoneTransform& object, const Pose* pose) noexcept {
    BoneTransform out = object;
    if (!shows_bind(pose) && pose->root_active())
        out = concat(object, root_transform(*pose));
    out.rotation = quat_normalize(out.rotation);
    return out;
}

bool without_leg_pins(const Pose& pose, Pose& out) {
    const auto& limbs = pose.ik.limbs;
    // Legs pinned in an explicit non-Model space (World / Pelvis / Object)
    // intentionally override a playing locomotion clip so animators can plant
    // feet in World space over a clip. Only strip legacy Model-space leg pins.
    const bool strip_l = limbs[std::size_t(Limb::LegL)].enabled &&
                         limbs[std::size_t(Limb::LegL)].target_space == IkSpace::Model;
    const bool strip_r = limbs[std::size_t(Limb::LegR)].enabled &&
                         limbs[std::size_t(Limb::LegR)].target_space == IkSpace::Model;
    if (!strip_l && !strip_r)
        return false;
    out = pose;
    if (strip_l)
        out.ik.limbs[std::size_t(Limb::LegL)].enabled = false;
    if (strip_r)
        out.ik.limbs[std::size_t(Limb::LegR)].enabled = false;
    const bool any_remaining_limb =
        out.ik.limbs[std::size_t(Limb::ArmL)].enabled ||
        out.ik.limbs[std::size_t(Limb::ArmR)].enabled ||
        out.ik.limbs[std::size_t(Limb::LegL)].enabled ||
        out.ik.limbs[std::size_t(Limb::LegR)].enabled;
    if (!any_remaining_limb)
        out.ik.pelvis_z = 0.0f;
    return true;
}

bool LimbIk::any_limb() const noexcept {
    for (const LimbTarget& limb : limbs)
        if (limb.enabled)
            return true;
    return false;
}

bool LimbIk::active() const noexcept { return pelvis_z != 0.0f || any_limb(); }

bool LimbIk::same(const LimbIk& other) const noexcept {
    // Written so a NaN pelvis never compares the same.
    if (!(std::abs(pelvis_z - other.pelvis_z) <= kIkSameTolerance) || stretch != other.stretch)
        return false;
    for (std::size_t i = 0; i < kLimbCount; ++i)
        if (!limbs[i].same(other.limbs[i]))
            return false;
    return true;
}

float quantize_ik_roll(float degrees) noexcept {
    if (!finite(degrees))
        return 0.0f;
    const float clamped = std::clamp(degrees, -kIkRollMax, kIkRollMax);
    return float(std::lround(double(clamped) * 10.0)) / 10.0f;
}

float quantize_pelvis(float units) noexcept {
    if (!finite(units))
        return 0.0f;
    const float clamped = std::clamp(units, -kPelvisMax, kPelvisMax);
    return float(std::lround(double(clamped) * 10.0)) / 10.0f;
}

bool Pose::details_default() const noexcept {
    for (std::int8_t value : details)
        if (value != 0)
            return false;
    return true;
}

bool Pose::group_default(DetailGroup group) const noexcept {
    const std::size_t first = std::size_t(group) * kDetailGroupSize;
    if (first >= kDetailCount)
        return true;
    for (std::size_t i = first; i < first + kDetailGroupSize; ++i)
        if (details[i] != 0)
            return false;
    return true;
}

bool Pose::set_detail(Detail d, float value) noexcept {
    if (std::size_t(d) >= kDetailCount || !finite(value))
        return false;
    details[std::size_t(d)] = std::int8_t(clamp_detail(d, value));
    return true;
}

const DetailInfo& detail_info(Detail detail) noexcept {
    static constexpr DetailInfo kInfo[kDetailCount] = {
        {"preset_l", "Preset", 0, int(HandPreset::Count) - 1, false},
        {"curl_l", "Curl", -30, 100, false},
        {"spread_l", "Spread", -30, 100, false},
        {"thumb_l", "Thumb", -50, 100, false},
        {"preset_r", "Preset", 0, int(HandPreset::Count) - 1, false},
        {"curl_r", "Curl", -30, 100, false},
        {"spread_r", "Spread", -30, 100, false},
        {"thumb_r", "Thumb", -50, 100, false},
        {"look_at", "Look at camera", 0, 1, false},
        {"head_follow", "Head follow", 0, 60, false},
        {"eye_yaw", "Eye yaw", -40, 40, true},
        {"eye_pitch", "Eye pitch", -30, 30, true},
        {"blink", "Blink", 0, 100, false},
        {"smile", "Smile", -100, 100, false},
        {"brows", "Brows", -100, 100, false},
        {"jaw", "Jaw", 0, 100, false},
        {"krill_yaw", "Krill head yaw", -60, 60, true},
        {"krill_pitch", "Krill head pitch", -45, 45, true},
        {"krill_arms", "Krill arms", -100, 100, false},
        {"krill_bend", "Krill bend", -100, 100, false},
        {"wing_flap", "Wing flap", -100, 100, false},
        {"wing_fold", "Wing fold", 0, 100, false},
        {"tail_curl", "Tail curl", -100, 100, false},
        {"tail_sway", "Tail sway", -100, 100, false},
        {"preset", "Expression", 0, int(FacePreset::Count) - 1, false},
        {"strength", "Strength", 0, 100, false},
        {"squint", "Squint", -100, 100, false},
        {"sneer", "Sneer", 0, 100, false},
        {"pucker", "Pucker", -100, 100, false},
        {"brow_tilt", "Brow tilt", -100, 100, false},
        {"jaw_side", "Jaw side", -100, 100, false},
        {"tongue", "Tongue", 0, 100, false},
        {"blink_delta", "Blink L/R", -100, 100, false},
        {"smile_delta", "Smile L/R", -100, 100, false},
        {"brows_delta", "Brows L/R", -100, 100, false},
        {"squint_delta", "Squint L/R", -100, 100, false},
        {"cheek_l", "Cheek L", 0, 100, false},
        {"cheek_r", "Cheek R", 0, 100, false},
        {"upper_lip", "Upper lip", -100, 100, false},
        {"lower_lip", "Lower lip", -100, 100, false},
    };
    const std::size_t index = std::size_t(detail);
    return kInfo[index < kDetailCount ? index : 0];
}

int clamp_detail(Detail detail, float value) noexcept {
    const DetailInfo& info = detail_info(detail);
    if (!finite(value))
        return 0;
    const float clamped = std::clamp(value, float(info.min), float(info.max));
    return int(std::lround(clamped));
}

HandShape hand_preset_shape(HandPreset preset) noexcept {
    switch (preset) {
    case HandPreset::Relax:
        return {35, 10, 20};
    case HandPreset::Fist:
        return {100, 0, 90};
    case HandPreset::Grip:
        return {70, 0, 60};
    case HandPreset::Point:
        return {100, 0, 85};
    case HandPreset::Open:
        return {-15, 70, -30};
    default:
        return {0, 0, 0};
    }
}

const BoneAngles* Pose::find(std::uint32_t key) const noexcept {
    for (const auto& bone : bones)
        if (bone.key == key)
            return &bone.angles;
    return nullptr;
}

bool Pose::set_bone(std::uint32_t key, BoneAngles angles) {
    if (!is_bone_key(key) || !finite(angles.pitch) || !finite(angles.yaw) || !finite(angles.roll))
        return false;
    angles.pitch = std::clamp(angles.pitch, -kBoneAngleLimit, kBoneAngleLimit);
    angles.yaw = std::clamp(angles.yaw, -kBoneAngleLimit, kBoneAngleLimit);
    angles.roll = std::clamp(angles.roll, -kBoneAngleLimit, kBoneAngleLimit);
    for (auto it = bones.begin(); it != bones.end(); ++it) {
        if (it->key != key)
            continue;
        if (angles.zero())
            bones.erase(it);
        else
            it->angles = angles;
        return true;
    }
    if (!angles.zero())
        bones.push_back({key, angles});
    return true;
}

bool Pose::set_control(Control control, float degrees) noexcept {
    if (std::size_t(control) >= kControlCount || !finite(degrees))
        return false;
    controls[std::size_t(control)] = clamp_control(control, degrees);
    return true;
}

namespace {

void apply(std::vector<Quat>& deltas, int bone, const Quat& q) {
    if (bone < 0 || std::size_t(bone) >= deltas.size())
        return;
    deltas[std::size_t(bone)] = quat_normalize(quat_multiply(q, deltas[std::size_t(bone)]));
}

void apply_axis(std::vector<Quat>& deltas, int bone, const float axis[3], float degrees) {
    if (degrees == 0.0f)
        return;
    apply(deltas, bone, quat_axis_angle(axis, degrees * kDegToRad));
}

void bend_axis(const std::vector<BoneTransform>& bind, int from, int to, const float target[3],
               const float fallback[3], float axis[3]) {
    axis[0] = fallback[0];
    axis[1] = fallback[1];
    axis[2] = fallback[2];
    if (from < 0 || to < 0 || std::size_t(from) >= bind.size() || std::size_t(to) >= bind.size())
        return;
    float d[3] = {bind[to].position[0] - bind[from].position[0],
                  bind[to].position[1] - bind[from].position[1],
                  bind[to].position[2] - bind[from].position[2]};
    const float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(length > 1e-3f))
        return;
    const float c[3] = {d[1] * target[2] - d[2] * target[1], d[2] * target[0] - d[0] * target[2],
                        d[0] * target[1] - d[1] * target[0]};
    const float cl = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
    if (!(cl > 0.2f * length))
        return;
    axis[0] = c[0] / cl;
    axis[1] = c[1] / cl;
    axis[2] = c[2] / cl;
}

int child_of(const Skeleton& skeleton, int bone, int preferred) {
    if (preferred >= 0 && std::size_t(preferred) < skeleton.parents.size() &&
        skeleton.parents[std::size_t(preferred)] == bone)
        return preferred;
    for (std::size_t i = 0; i < skeleton.parents.size(); ++i)
        if (skeleton.parents[i] == bone)
            return int(i);
    return -1;
}

}

std::vector<Quat> pose_deltas(const Skeleton& skeleton, const RigMap& map, const Pose& pose,
                              const Skeleton* reference) {
    std::vector<Quat> deltas = quick_deltas(skeleton, map, pose, reference);
    apply_overrides(skeleton, pose, deltas);
    return deltas;
}

std::vector<Quat> posed_carry(const Skeleton& skeleton, const Skeleton* reference) {
    std::vector<Quat> carry(skeleton.size());
    if (!reference || reference == &skeleton || reference->size() != skeleton.size() ||
        reference->parents != skeleton.parents)
        return carry;
    std::vector<BoneTransform> posed, upright;
    if (!solve_model(skeleton, {}, posed) || !solve_model(*reference, {}, upright))
        return carry;
    for (std::size_t i = 0; i < skeleton.size(); ++i) {
        const int parent = skeleton.parents[i];
        if (parent < 0)
            continue;
        const Quat& a = posed[std::size_t(parent)].rotation;
        const Quat& b = upright[std::size_t(parent)].rotation;
        if (a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w)
            continue;
        carry[i] = quat_normalize(quat_multiply(quat_normalize(posed[std::size_t(parent)].rotation),
                                                quat_conjugate(quat_normalize(
                                                    upright[std::size_t(parent)].rotation))));
    }
    return carry;
}

std::vector<Quat> quick_deltas(const Skeleton& skeleton, const RigMap& map, const Pose& pose,
                               const Skeleton* reference) {
    std::vector<Quat> deltas(skeleton.size());
    if (!valid_skeleton(skeleton))
        return deltas;
    std::vector<BoneTransform> bind;
    solve_model(skeleton, {}, bind);
    const auto value = [&pose](Control control) {
        return clamp_control(control, pose.controls[std::size_t(control)]);
    };
    bool edited = false;
    for (float v : pose.controls)
        edited |= v != 0.0f;
    if (!edited)
        return deltas;
    const std::vector<Quat> carry = posed_carry(skeleton, reference);
    const auto axis_of = [&carry](int bone, const float axis[3], float out[3]) {
        if (bone < 0 || std::size_t(bone) >= carry.size()) {
            out[0] = axis[0];
            out[1] = axis[1];
            out[2] = axis[2];
            return;
        }
        quat_rotate(carry[std::size_t(bone)], axis, out);
    };
    const auto turn = [&](int bone, const float axis[3], float degrees) {
        if (bone < 0 || degrees == 0.0f)
            return;
        float a[3];
        axis_of(bone, axis, a);
        apply_axis(deltas, bone, a, degrees);
    };
    static constexpr float kX[3] = {1, 0, 0}, kNegX[3] = {-1, 0, 0};
    static constexpr float kY[3] = {0, 1, 0}, kNegY[3] = {0, -1, 0};
    static constexpr float kZ[3] = {0, 0, 1};

    const auto head_split = [&](const float axis[3], float degrees) {
        if (degrees == 0.0f)
            return;
        const bool neck = !map.neck.empty();
        const bool head = map.head >= 0;
        const float head_part = head ? (neck ? 0.6f : 1.0f) : 0.0f;
        if (head)
            turn(map.head, axis, degrees * head_part);
        if (neck) {
            const float each = degrees * (1.0f - head_part) / float(map.neck.size());
            for (int bone : map.neck)
                turn(bone, axis, each);
        }
    };
    head_split(kZ, value(Control::HeadYaw));
    head_split(kY, value(Control::HeadPitch));
    head_split(kX, value(Control::HeadRoll));

    if (!map.spine.empty()) {
        const float n = float(map.spine.size());
        for (int bone : map.spine) {
            turn(bone, kZ, value(Control::SpineTwist) / n);
            turn(bone, kY, value(Control::SpineBend) / n);
            turn(bone, kX, value(Control::SpineLean) / n);
        }
    }

    for (int side = 0; side < 2; ++side) {
        const Control raise = side == 0 ? Control::ArmRaiseL : Control::ArmRaiseR;
        const Control swing = side == 0 ? Control::ArmSwingL : Control::ArmSwingR;
        const Control elbow = side == 0 ? Control::ElbowL : Control::ElbowR;
        const Control stride = side == 0 ? Control::LegStrideL : Control::LegStrideR;
        const Control knee = side == 0 ? Control::KneeL : Control::KneeR;
        const int arm = map.arm_upper[side];
        const int clavicle = map.clavicle[side];
        const int frame = clavicle >= 0 && arm >= 0 &&
                                  std::size_t(arm) < skeleton.parents.size() &&
                                  skeleton.parents[std::size_t(arm)] == clavicle
                              ? clavicle
                              : arm;
        const auto turn_arm = [&](const float axis[3], float degrees) {
            if (arm < 0 || degrees == 0.0f)
                return;
            float a[3];
            axis_of(frame, axis, a);
            apply_axis(deltas, arm, a, degrees);
        };
        turn_arm(side == 0 ? kX : kNegX, value(raise));
        turn_arm(kNegY, value(swing));
        if (map.arm_lower[side] >= 0 && value(elbow) != 0.0f) {
            static constexpr float kForward[3] = {1, 0, 0};
            float forward[3], fallback[3], axis[3]{};
            axis_of(map.arm_lower[side], kForward, forward);
            axis_of(map.arm_lower[side], kNegY, fallback);
            const int to = child_of(skeleton, map.arm_lower[side], map.hand[side]);
            bend_axis(bind, map.arm_lower[side], to, forward, fallback, axis);
            apply_axis(deltas, map.arm_lower[side], axis, value(elbow));
        }
        turn(map.leg_upper[side], kNegY, value(stride));
        if (map.leg_lower[side] >= 0 && value(knee) != 0.0f) {
            static constexpr float kBack[3] = {-1, 0, 0};
            float back[3], fallback[3], axis[3]{};
            axis_of(map.leg_lower[side], kBack, back);
            axis_of(map.leg_lower[side], kY, fallback);
            const int to = child_of(skeleton, map.leg_lower[side], map.ankle[side]);
            bend_axis(bind, map.leg_lower[side], to, back, fallback, axis);
            apply_axis(deltas, map.leg_lower[side], axis, value(knee));
        }
    }

    return deltas;
}

void apply_overrides(const Skeleton& skeleton, const Pose& pose, std::vector<Quat>& deltas) {
    if (pose.bones.empty() || deltas.size() != skeleton.size())
        return;
    for (std::size_t i = 0; i < skeleton.size(); ++i) {
        const BoneAngles* angles = pose.find(bone_key(skeleton.names[i]));
        if (angles && !angles->zero())
            apply(deltas, int(i), angles_quat(*angles));
    }
}

namespace {

BoneTransform inverse(const BoneTransform& t) noexcept {
    BoneTransform out{};
    out.rotation = quat_conjugate(quat_normalize(t.rotation));
    out.scale = 1.0f / t.scale;
    const float minus[3] = {-t.position[0] * out.scale, -t.position[1] * out.scale,
                            -t.position[2] * out.scale};
    quat_rotate(out.rotation, minus, out.position);
    return out;
}

bool finite_transform(const BoneTransform& t) noexcept {
    for (float v : {t.position[0], t.position[1], t.position[2], t.scale, t.rotation.x,
                    t.rotation.y, t.rotation.z, t.rotation.w})
        if (!finite(v))
            return false;
    return t.scale > 1e-4f && t.scale < 1e4f;
}

// The FK parent of every bone: its own, or its carrier when attached. Empty
// when a bone is attached twice, an index is out of range, an offset is not
// finite or the carriers close a loop.
std::vector<int> carried_parents(const Skeleton& skeleton, const std::vector<Attachment>& attach) {
    const std::size_t count = skeleton.size();
    std::vector<int> parent(skeleton.parents.begin(), skeleton.parents.end());
    std::vector<char> attached(count, 0);
    for (const Attachment& a : attach) {
        if (a.bone < 0 || a.carrier < 0 || std::size_t(a.bone) >= count ||
            std::size_t(a.carrier) >= count || a.bone == a.carrier ||
            attached[std::size_t(a.bone)] || !finite_transform(a.offset))
            return {};
        attached[std::size_t(a.bone)] = 1;
        parent[std::size_t(a.bone)] = a.carrier;
    }
    for (std::size_t i = 0; i < count; ++i) {
        int at = int(i);
        for (std::size_t steps = 0; at >= 0; ++steps) {
            if (steps > count)
                return {};
            at = parent[std::size_t(at)];
        }
    }
    return parent;
}

}

bool valid_attachments(const Skeleton& skeleton, const std::vector<Attachment>& attach) noexcept {
    try {
        return valid_skeleton(skeleton) &&
               (attach.empty() || !carried_parents(skeleton, attach).empty());
    } catch (...) {
        return false;
    }
}

bool solve_model(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 std::vector<BoneTransform>& out) {
    return solve_model(skeleton, deltas, {}, out);
}

bool solve_model(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const std::vector<Attachment>& attach, std::vector<BoneTransform>& out) {
    ModelSolve solve;
    if (!solve_model(skeleton, deltas, attach, solve))
        return false;
    out.swap(solve.posed);
    return true;
}

bool solve_model(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const std::vector<Attachment>& attach, ModelSolve& out) {
    if (!valid_skeleton(skeleton))
        return false;
    const std::size_t count = skeleton.size();
    if (!deltas.empty() && deltas.size() != count)
        return false;
    std::vector<int> parents;
    std::vector<BoneTransform> locals(skeleton.bind_local);
    if (attach.empty()) {
        parents.assign(skeleton.parents.begin(), skeleton.parents.end());
    } else {
        parents = carried_parents(skeleton, attach);
        if (parents.empty())
            return false;
        for (const Attachment& a : attach)
            locals[std::size_t(a.bone)] = a.offset;
    }
    std::vector<BoneTransform> bind(count), posed(count);
    std::vector<char> done(count, 0);
    std::vector<int> chain;
    const auto solve = [&](std::size_t i) {
        BoneTransform local = locals[i];
        local.rotation = quat_normalize(local.rotation);
        const int parent = parents[i];
        bind[i] = parent < 0 ? local : concat(bind[std::size_t(parent)], local);
        if (!deltas.empty()) {
            const Quat delta = quat_normalize(deltas[i]);
            if (parent < 0) {
                local.rotation = quat_normalize(quat_multiply(delta, local.rotation));
            } else {
                const Quat& bp = bind[std::size_t(parent)].rotation;
                local.rotation = quat_normalize(quat_multiply(
                    quat_conjugate(bp), quat_multiply(delta, quat_multiply(bp, local.rotation))));
            }
        }
        posed[i] = parent < 0 ? local : concat(posed[std::size_t(parent)], local);
        done[i] = 1;
    };
    for (std::size_t i = 0; i < count; ++i) {
        chain.clear();
        for (int at = int(i); at >= 0 && !done[std::size_t(at)]; at = parents[std::size_t(at)])
            chain.push_back(at);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            solve(std::size_t(*it));
    }
    out.posed.swap(posed);
    out.base.swap(bind);
    out.parents.swap(parents);
    return true;
}

bool solve_world(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const BoneTransform& root, Matrix3x4* out, std::size_t out_count) {
    return solve_world(skeleton, deltas, {}, root, out, out_count);
}

bool solve_world(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const std::vector<Attachment>& attach, const BoneTransform& root,
                 Matrix3x4* out, std::size_t out_count) {
    if (!out || out_count < skeleton.size())
        return false;
    std::vector<BoneTransform> model;
    if (!solve_model(skeleton, deltas, attach, model))
        return false;
    BoneTransform base = root;
    base.rotation = quat_normalize(base.rotation);
    for (std::size_t i = 0; i < model.size(); ++i)
        out[i] = to_matrix(concat(base, model[i]));
    return true;
}

const PresetEntry* idle_presets(std::size_t& count) noexcept {
    count = generated::kIdlePresetCount;
    return generated::kIdlePresets;
}

namespace {
const std::array<PresetBone, generated::kIdleBoneCount>& decode_idle_bones() noexcept {
    static const auto kDecoded = []() noexcept {
        std::array<PresetBone, generated::kIdleBoneCount> out{};
        std::size_t chunk_i = 0;
        const char* p = generated::kIdleBonesB64ChunkCount ? generated::kIdleBonesB64Chunks[0] : "";
        std::uint32_t acc = 0;
        int bits = 0;
        auto b64_val = [](unsigned char c) noexcept -> int {
            if (c >= 'A' && c <= 'Z') return c - 'A';
            if (c >= 'a' && c <= 'z') return c - 'a' + 26;
            if (c >= '0' && c <= '9') return c - '0' + 52;
            if (c == '+') return 62;
            if (c == '/') return 63;
            return -1;
        };
        auto next_byte = [&](std::uint8_t& byte) noexcept -> bool {
            while (bits < 8) {
                while (!*p) {
                    if (++chunk_i >= generated::kIdleBonesB64ChunkCount)
                        return false;
                    p = generated::kIdleBonesB64Chunks[chunk_i];
                }
                const unsigned char c = static_cast<unsigned char>(*p++);
                if (c == '=')
                    return false;
                const int v = b64_val(c);
                if (v < 0)
                    continue;
                acc = (acc << 6) | std::uint32_t(v);
                bits += 6;
            }
            bits -= 8;
            byte = static_cast<std::uint8_t>((acc >> bits) & 0xffu);
            return true;
        };
        auto read_uvar = [&]() noexcept -> std::uint32_t {
            std::uint32_t val = 0, shift = 0;
            std::uint8_t b = 0;
            while (next_byte(b)) {
                val |= std::uint32_t(b & 0x7fu) << shift;
                if (!(b & 0x80u))
                    break;
                shift += 7;
            }
            return val;
        };
        auto read_svar = [&]() noexcept -> std::int32_t {
            const std::uint32_t u = read_uvar();
            return std::int32_t((u >> 1) ^ (~(u & 1u) + 1u));
        };
        std::uint32_t key = 0;
        for (std::size_t i = 0; i < generated::kIdleBoneCount; ++i) {
            std::uint8_t mask = 0;
            if (!next_byte(mask))
                break;
            if (mask & 0x80u)
                key = 0;
            key += read_uvar();
            std::int32_t v[7]{};
            for (int c = 0; c < 7; ++c)
                if (mask & (1u << c))
                    v[c] = read_svar();
            PresetBone& bone = out[i];
            bone.key = key;
            bone.rotation[0] = float(double(v[0]) / 100000.0);
            bone.rotation[1] = float(double(v[1]) / 100000.0);
            bone.rotation[2] = float(double(v[2]) / 100000.0);
            bone.rotation[3] = float(1.0 + double(v[3]) / 100000.0);
            bone.position[0] = float(double(v[4]) / 1000.0);
            bone.position[1] = float(double(v[5]) / 1000.0);
            bone.position[2] = float(double(v[6]) / 1000.0);
        }
        return out;
    }();
    return kDecoded;
}
}  // namespace

const PresetBone* preset_bones(const PresetEntry& entry) noexcept {
    if (std::size_t(entry.first) + entry.count > generated::kIdleBoneCount)
        return nullptr;
    return decode_idle_bones().data() + entry.first;
}

const PresetAttach* preset_attachments(const PresetEntry& entry) noexcept {
    if (!entry.attach_count ||
        std::size_t(entry.attach_first) + entry.attach_count > generated::kIdleAttachCount)
        return nullptr;
    return generated::kIdleAttach + entry.attach_first;
}

const PresetEntry* find_idle_preset(std::string_view model) noexcept {
    char path[256];
    if (model.size() >= 2 && model[model.size() - 2] == '_' &&
        lower(model[model.size() - 1]) == 'c')
        model.remove_suffix(2);
    if (model.empty() || model.size() >= sizeof(path))
        return nullptr;
    std::size_t len = model.size();
    for (std::size_t i = 0; i < len; ++i) {
        const char c = model[i];
        if (c == '\0')
            return nullptr;
        path[i] = c == '\\' ? '/' : lower(c);
    }
    static constexpr std::string_view kShadow = "models/dolly_stock/";
    if (len > kShadow.size() && std::string_view(path, kShadow.size()) == kShadow) {
        std::memmove(path + 7, path + kShadow.size(), len - kShadow.size());
        len -= (kShadow.size() - 7);
    }
    const std::string_view key(path, len);
    const PresetEntry* begin = generated::kIdlePresets;
    const PresetEntry* end = begin + generated::kIdlePresetCount;
    const PresetEntry* found = std::lower_bound(
        begin, end, key,
        [](const PresetEntry& entry, std::string_view value) { return entry.model < value; });
    return found != end && key == found->model ? found : nullptr;
}

std::size_t apply_preset(const Skeleton& bind, const PresetBone* bones, std::size_t count,
                         Skeleton& out) {
    if (!bones || !count || !valid_skeleton(bind))
        return 0;
    Skeleton result = bind;
    std::size_t matched = 0;
    for (std::size_t i = 0; i < result.size(); ++i) {
        const std::uint32_t key = bone_key(result.names[i]);
        for (std::size_t b = 0; b < count; ++b) {
            const PresetBone& bone = bones[b];
            if (bone.key != key)
                continue;
            const Quat q{bone.rotation[0], bone.rotation[1], bone.rotation[2], bone.rotation[3]};
            bool ok = finite(bone.position[0]) && finite(bone.position[1]) &&
                      finite(bone.position[2]);
            const float length = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
            ok = ok && finite(length) && std::abs(length - 1.0f) < 1e-2f;
            if (ok) {
                auto& local = result.bind_local[i];
                local.rotation = quat_normalize(q);
                for (int axis = 0; axis < 3; ++axis)
                    local.position[axis] = bone.position[axis];
                ++matched;
            }
            break;
        }
    }
    if (matched * 2 < count || !valid_skeleton(result))
        return 0;
    out = std::move(result);
    return matched;
}

std::vector<Attachment> resolve_attachments(const Skeleton& idle, const PresetAttach* pairs,
                                            std::size_t count) {
    std::vector<Attachment> out;
    if (!pairs || !count || !valid_skeleton(idle))
        return out;
    std::vector<BoneTransform> model;
    if (!solve_model(idle, {}, model))
        return out;
    const auto find = [&idle](std::uint32_t key) {
        for (std::size_t i = 0; i < idle.size(); ++i)
            if (bone_key(idle.names[i]) == key)
                return int(i);
        return -1;
    };
    for (std::size_t p = 0; p < count; ++p) {
        Attachment a;
        a.bone = find(pairs[p].bone);
        a.carrier = find(pairs[p].carrier);
        if (a.bone < 0 || a.carrier < 0)
            continue;
        a.offset = concat(inverse(model[std::size_t(a.carrier)]), model[std::size_t(a.bone)]);
        out.push_back(a);
        if (carried_parents(idle, out).empty())
            out.pop_back();
    }
    return out;
}

bool Bounds::valid() const noexcept {
    for (int axis = 0; axis < 3; ++axis)
        if (!finite(mins[axis]) || !finite(maxs[axis]) || mins[axis] > maxs[axis])
            return false;
    return true;
}

bool posed_bounds(const Matrix3x4* matrices, std::size_t count, float padding, float scale,
                  const Bounds* base, Bounds& out) noexcept {
    if (!matrices || !count || count > kMaxBones)
        return false;
    if (!finite(padding) || padding < 0.0f)
        padding = 0.0f;
    if (!finite(scale))
        scale = 1.0f;
    const float pad = padding * std::clamp(scale, 0.05f, 20.0f);
    Bounds box{};
    bool any = false;
    for (std::size_t bone = 0; bone < count; ++bone) {
        const float p[3] = {matrices[bone].m[0][3], matrices[bone].m[1][3],
                            matrices[bone].m[2][3]};
        if (!finite(p[0]) || !finite(p[1]) || !finite(p[2]))
            continue;
        for (int axis = 0; axis < 3; ++axis) {
            if (!any || p[axis] - pad < box.mins[axis])
                box.mins[axis] = p[axis] - pad;
            if (!any || p[axis] + pad > box.maxs[axis])
                box.maxs[axis] = p[axis] + pad;
        }
        any = true;
    }
    if (!any)
        return false;
    for (int axis = 0; axis < 3; ++axis)
        if (!(box.maxs[axis] - box.mins[axis] <= kPoseBoundsMaxExtent))
            return false;
    if (base && base->valid()) {
        for (int axis = 0; axis < 3; ++axis) {
            box.mins[axis] = std::min(box.mins[axis], base->mins[axis]);
            box.maxs[axis] = std::max(box.maxs[axis], base->maxs[axis]);
        }
    }
    if (!box.valid())
        return false;
    out = box;
    return true;
}

bool contains(const Bounds& outer, const Bounds& inner) noexcept {
    if (!outer.valid() || !inner.valid())
        return false;
    for (int axis = 0; axis < 3; ++axis)
        if (inner.mins[axis] < outer.mins[axis] || inner.maxs[axis] > outer.maxs[axis])
            return false;
    return true;
}

bool all_bone(const std::vector<BoneClass>& classes, const std::vector<std::int16_t>& parents,
              std::size_t bone) noexcept {
    if (bone >= classes.size())
        return false;
    const BoneClass& cls = classes[bone];
    if (cls.helper)
        return false;
    if (cls.role != Role::None)
        return cls.rank <= 1 && cls.region != Region::Extras;
    if (cls.region != Region::Extras || bone >= parents.size())
        return false;
    int ancestor = parents[bone];
    while (ancestor >= 0 && std::size_t(ancestor) < classes.size() &&
           classes[std::size_t(ancestor)].helper) {
        const int next = parents[std::size_t(ancestor)];
        if (next >= ancestor)
            break;
        ancestor = next;
    }
    if (ancestor >= 0 && std::size_t(ancestor) < classes.size() &&
        classes[std::size_t(ancestor)].region == Region::Extras)
        return false;
    for (std::size_t child = bone + 1; child < parents.size() && child < classes.size(); ++child)
        if (parents[child] == int(bone) && !classes[child].helper)
            return true;
    return false;
}

std::vector<int> handle_bones(const std::vector<BoneClass>& classes, Region region,
                              std::size_t cap) {
    return handle_bones(classes, {}, region, cap);
}

std::vector<int> handle_bones(const std::vector<BoneClass>& classes,
                              const std::vector<std::int16_t>& parents, Region region,
                              std::size_t cap) {
    std::vector<int> picked, plain, helpers;
    const bool all = region == Region::Count;
    std::vector<int> depth(classes.size(), 0);
    if (parents.size() == classes.size())
        for (std::size_t bone = 0; bone < classes.size(); ++bone) {
            int parent = parents[bone];
            if (!classes[bone].helper) {
                while (parent >= 0 && std::size_t(parent) < bone &&
                       classes[std::size_t(parent)].helper) {
                    const int next = parents[std::size_t(parent)];
                    if (next >= parent)
                        break;
                    parent = next;
                }
            }
            if (parent >= 0 && std::size_t(parent) < bone &&
                classes[std::size_t(parent)].region == classes[bone].region)
                depth[bone] = depth[std::size_t(parent)] + 1;
        }
    for (std::size_t bone = 0; bone < classes.size(); ++bone) {
        const BoneClass& cls = classes[bone];
        const bool role = cls.role != Role::None && !cls.helper;
        if (all) {
            if (parents.size() == classes.size() ? all_bone(classes, parents, bone)
                                                  : role && cls.rank <= 1)
                (role ? picked : plain).push_back(int(bone));
            continue;
        }
        if (cls.region != region || (cls.helper && region != Region::Other))
            continue;
        (role ? picked : cls.helper ? helpers : plain).push_back(int(bone));
    }
    const auto shallow_first = [&depth](int a, int b) {
        return depth[std::size_t(a)] != depth[std::size_t(b)]
                   ? depth[std::size_t(a)] < depth[std::size_t(b)]
                   : a < b;
    };
    std::stable_sort(plain.begin(), plain.end(), shallow_first);
    std::stable_sort(helpers.begin(), helpers.end(), shallow_first);
    for (const auto* group : {&plain, &helpers})
        for (int bone : *group)
            if (picked.size() < cap)
                picked.push_back(bone);
    if (picked.size() > cap)
        picked.resize(cap);
    std::sort(picked.begin(), picked.end());
    return picked;
}

int pick_dot(const ScreenDot* dots, std::size_t count, float x, float y, float radius) noexcept {
    if (!dots || !finite(x) || !finite(y) || !(radius > 0.0f))
        return -1;
    int best = -1;
    float best_sq = radius * radius;
    for (std::size_t i = 0; i < count; ++i) {
        const ScreenDot& dot = dots[i];
        if (!dot.visible || dot.bone < 0 || !finite(dot.x) || !finite(dot.y))
            continue;
        const float dx = dot.x - x, dy = dot.y - y;
        const float sq = dx * dx + dy * dy;
        if (sq <= best_sq) {
            best_sq = sq;
            best = dot.bone;
        }
    }
    return best;
}

ViewportClick resolve_click(bool over_chrome, bool dragging, bool gizmo_handle, int bone_dot,
                            int object_marker) noexcept {
    if (over_chrome)
        return ViewportClick::Chrome;
    if (dragging)
        return ViewportClick::Drag;
    if (gizmo_handle)
        return ViewportClick::Gizmo;
    if (bone_dot >= 0)
        return ViewportClick::Bone;
    if (object_marker >= 0)
        return ViewportClick::Object;
    return ViewportClick::None;
}

ViewportClick resolve_click(bool over_chrome, bool dragging, bool gizmo_handle, int ring,
                            int bone_dot, int object_marker) noexcept {
    if (over_chrome)
        return ViewportClick::Chrome;
    if (dragging)
        return ViewportClick::Drag;
    if (gizmo_handle)
        return ViewportClick::Gizmo;
    if (ring >= 0)
        return ViewportClick::Ring;
    if (bone_dot >= 0)
        return ViewportClick::Bone;
    if (object_marker >= 0)
        return ViewportClick::Object;
    return ViewportClick::None;
}

namespace {

constexpr double kPi = 3.14159265358979323846;

struct RingBasis {
    SourceAxes axes;
    double tan_x = 0, tan_y = 0;
};

bool ring_basis(const RingCamera& camera, RingBasis& out) noexcept {
    for (double value : camera.pose)
        if (!std::isfinite(value))
            return false;
    if (!std::isfinite(camera.horizontal_fov) || camera.horizontal_fov <= 1.0 ||
        camera.horizontal_fov >= 179.0 || !std::isfinite(camera.width) ||
        !std::isfinite(camera.height) || camera.width < 1.0 || camera.height < 1.0 ||
        camera.width > 65536.0 || camera.height > 65536.0)
        return false;
    out.axes = source_axes(camera.pose[3], camera.pose[4], camera.pose[5]);
    out.tan_x = std::tan(camera.horizontal_fov * kPi / 360.0);
    out.tan_y = out.tan_x / (camera.width / camera.height);
    return std::isfinite(out.tan_x) && out.tan_x > 0.0 && out.tan_y > 0.0;
}

double dot3(const double a[3], const std::array<double, 3>& b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

void rotate_unit(const Quat& q, const float in[3], float out[3]) noexcept {
    quat_rotate(q, in, out);
    const float length = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
    if (length > 1e-6f && finite(length)) {
        for (int i = 0; i < 3; ++i)
            out[i] /= length;
    } else {
        for (int i = 0; i < 3; ++i)
            out[i] = in[i];
    }
}

float screen_angle(const float centre[2], float x, float y) noexcept {
    return std::atan2(y - centre[1], x - centre[0]);
}

float segment_sq(float px, float py, const float a[2], const float b[2]) noexcept {
    const float abx = b[0] - a[0], aby = b[1] - a[1];
    const float length_sq = abx * abx + aby * aby;
    float t = 0.0f;
    if (length_sq > 1e-6f)
        t = std::clamp(((px - a[0]) * abx + (py - a[1]) * aby) / length_sq, 0.0f, 1.0f);
    const float dx = px - (a[0] + abx * t), dy = py - (a[1] + aby * t);
    return dx * dx + dy * dy;
}

}

bool ring_project(const RingCamera& camera, const double world[3], float& x, float& y) noexcept {
    RingBasis basis{};
    if (!world || !ring_basis(camera, basis))
        return false;
    const double relative[3] = {world[0] - camera.pose[0], world[1] - camera.pose[1],
                                world[2] - camera.pose[2]};
    const double depth = dot3(relative, basis.axes.forward);
    const double across = dot3(relative, basis.axes.right);
    const double rise = dot3(relative, basis.axes.up);
    if (!std::isfinite(depth) || !std::isfinite(across) || !std::isfinite(rise) || depth < 1.0)
        return false;
    const double sx = (0.5 + 0.5 * across / (depth * basis.tan_x)) * camera.width;
    const double sy = (0.5 - 0.5 * rise / (depth * basis.tan_y)) * camera.height;
    if (!std::isfinite(sx) || !std::isfinite(sy) || std::abs(sx) > 1e7 || std::abs(sy) > 1e7)
        return false;
    x = float(sx);
    y = float(sy);
    return true;
}

double ring_world_radius(const RingCamera& camera, const double centre[3],
                         float radius_px) noexcept {
    RingBasis basis{};
    if (!centre || !ring_basis(camera, basis) || !(radius_px > 0.0f) || !finite(radius_px))
        return 0.0;
    const double relative[3] = {centre[0] - camera.pose[0], centre[1] - camera.pose[1],
                                centre[2] - camera.pose[2]};
    const double depth = dot3(relative, basis.axes.forward);
    if (!std::isfinite(depth) || depth < 1.0)
        return 0.0;
    return double(radius_px) * 2.0 * depth * basis.tan_x / camera.width;
}

void ring_axes(const Quat& frame, const BoneAngles& angles, float axes[3][3]) noexcept {
    static constexpr float kX[3] = {1, 0, 0}, kY[3] = {0, 1, 0}, kZ[3] = {0, 0, 1};
    const Quat base = quat_normalize(frame);
    const Quat yaw = quat_axis_angle(kZ, angles.yaw * kDegToRad);
    const Quat pitch = quat_axis_angle(kY, angles.pitch * kDegToRad);
    const Quat yawed = quat_normalize(quat_multiply(base, yaw));
    const Quat pitched = quat_normalize(quat_multiply(yawed, pitch));
    rotate_unit(yawed, kY, axes[0]);
    rotate_unit(base, kZ, axes[1]);
    rotate_unit(pitched, kX, axes[2]);
}

bool build_rings(const RingCamera& camera, const double centre[3], const Quat& frame,
                 const BoneAngles& angles, float radius_px, RingShape& out) noexcept {
    RingShape shape{};
    shape.radius_px = radius_px;
    if (!centre || !(radius_px > 0.0f) || !finite(radius_px))
        return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(centre[i]))
            return false;
    if (!ring_project(camera, centre, shape.centre[0], shape.centre[1]))
        return false;
    shape.centre_visible = true;
    const double radius = ring_world_radius(camera, centre, radius_px);
    if (!(radius > 0.0) || !std::isfinite(radius))
        return false;
    ring_axes(frame, angles, shape.axes);
    double view[3] = {centre[0] - camera.pose[0], centre[1] - camera.pose[1],
                      centre[2] - camera.pose[2]};
    const double view_length =
        std::sqrt(view[0] * view[0] + view[1] * view[1] + view[2] * view[2]);
    for (double& value : view)
        value = view_length > 1e-9 ? value / view_length : 0.0;
    for (int ring = 0; ring < 3; ++ring) {
        const float* a = shape.axes[ring];
        shape.facing[ring] = float(std::abs(a[0] * view[0] + a[1] * view[1] + a[2] * view[2]));
        const bool upright = std::abs(a[2]) < 0.9f;
        const double h[3] = {upright ? 0.0 : 1.0, 0.0, upright ? 1.0 : 0.0};
        double u[3] = {a[1] * h[2] - a[2] * h[1], a[2] * h[0] - a[0] * h[2],
                       a[0] * h[1] - a[1] * h[0]};
        const double u_length = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (!(u_length > 1e-9))
            return false;
        for (double& value : u)
            value /= u_length;
        const double v[3] = {a[1] * u[2] - a[2] * u[1], a[2] * u[0] - a[0] * u[2],
                             a[0] * u[1] - a[1] * u[0]};
        for (int k = 0; k < kRingSegments; ++k) {
            const double t = 2.0 * kPi * double(k) / double(kRingSegments);
            const double c = std::cos(t) * radius, s = std::sin(t) * radius;
            const double world[3] = {centre[0] + u[0] * c + v[0] * s,
                                     centre[1] + u[1] * c + v[1] * s,
                                     centre[2] + u[2] * c + v[2] * s};
            shape.visible[ring][k] = ring_project(camera, world, shape.points[ring][k][0],
                                                  shape.points[ring][k][1]);
        }
    }
    out = shape;
    return true;
}

int pick_ring(const RingShape& shape, float x, float y, float tolerance, int* segment) noexcept {
    if (segment)
        *segment = -1;
    if (!shape.centre_visible || !finite(x) || !finite(y) || !(tolerance > 0.0f))
        return -1;
    int best = -1, best_segment = -1;
    float best_sq = tolerance * tolerance;
    for (int ring = 0; ring < 3; ++ring) {
        for (int k = 0; k < kRingSegments; ++k) {
            const int next = (k + 1) % kRingSegments;
            if (!shape.visible[ring][k] || !shape.visible[ring][next])
                continue;
            const float sq = segment_sq(x, y, shape.points[ring][k], shape.points[ring][next]);
            if (sq <= best_sq) {
                best_sq = sq;
                best = ring;
                best_segment = k;
            }
        }
    }
    if (segment)
        *segment = best_segment;
    return best;
}

bool ring_drag_begin(const RingShape& shape, int ring, float x, float y, RingDrag& drag) noexcept {
    if (ring < 0 || ring > 2 || !shape.centre_visible || !finite(x) || !finite(y))
        return false;
    int grab = -1;
    float best = 0.0f;
    for (int k = 0; k < kRingSegments; ++k) {
        if (!shape.visible[ring][k])
            continue;
        const float dx = shape.points[ring][k][0] - x, dy = shape.points[ring][k][1] - y;
        const float sq = dx * dx + dy * dy;
        if (grab < 0 || sq < best) {
            best = sq;
            grab = k;
        }
    }
    if (grab < 0)
        return false;
    const int before = (grab + kRingSegments - 1) % kRingSegments;
    const int after = (grab + 1) % kRingSegments;
    RingDrag next{};
    next.ring = ring;
    next.centre[0] = shape.centre[0];
    next.centre[1] = shape.centre[1];
    next.radius_px = shape.radius_px > 1.0f ? shape.radius_px : kRingRadiusPx;
    next.anchor[0] = x;
    next.anchor[1] = y;
    const float* from = shape.points[ring][shape.visible[ring][before] ? before : grab];
    const float* to = shape.points[ring][shape.visible[ring][after] ? after : grab];
    float tx = to[0] - from[0], ty = to[1] - from[1];
    float length = std::sqrt(tx * tx + ty * ty);
    if (!(length > 1e-3f)) {
        tx = -(shape.points[ring][grab][1] - shape.centre[1]);
        ty = shape.points[ring][grab][0] - shape.centre[0];
        length = std::sqrt(tx * tx + ty * ty);
    }
    if (length > 1e-3f) {
        next.tangent[0] = tx / length;
        next.tangent[1] = ty / length;
    } else {
        next.tangent[0] = 1.0f;
        next.tangent[1] = 0.0f;
    }
    const float a0 = screen_angle(shape.centre, from[0], from[1]);
    const float a1 = screen_angle(shape.centre, to[0], to[1]);
    const float da = std::remainder(a1 - a0, 2.0f * float(kPi));
    next.sign = da >= 0.0f ? 1.0f : -1.0f;
    next.angular = shape.facing[ring] >= kRingEdgeOn && std::abs(da) > 1e-4f;
    next.last_angle = screen_angle(next.centre, x, y);
    next.turned = 0.0;
    drag = next;
    return true;
}

double ring_drag_update(RingDrag& drag, float x, float y) noexcept {
    if (drag.ring < 0 || !finite(x) || !finite(y))
        return drag.turned * 180.0 / kPi;
    if (drag.angular) {
        const float dx = x - drag.centre[0], dy = y - drag.centre[1];
        if (dx * dx + dy * dy >= 4.0f) {
            const float angle = std::atan2(dy, dx);
            const float step = std::remainder(angle - drag.last_angle, 2.0f * float(kPi));
            drag.turned += double(step) * double(drag.sign);
            drag.last_angle = angle;
        }
    } else {
        const float along =
            (x - drag.anchor[0]) * drag.tangent[0] + (y - drag.anchor[1]) * drag.tangent[1];
        drag.turned = double(along) / double(drag.radius_px);
    }
    return drag.turned * 180.0 / kPi;
}

float ring_value(float base_deg, double delta_deg, double rate, bool snap) noexcept {
    if (!finite(base_deg))
        base_deg = 0.0f;
    if (!std::isfinite(delta_deg) || !std::isfinite(rate))
        return std::clamp(base_deg, -kBoneAngleLimit, kBoneAngleLimit);
    double value = std::remainder(double(base_deg) + delta_deg * rate, 360.0);
    if (snap)
        value = std::remainder(std::round(value / double(kRingSnapDeg)) * double(kRingSnapDeg),
                               360.0);
    value = std::clamp(value, -double(kBoneAngleLimit), double(kBoneAngleLimit));
    return value == 0.0 ? 0.0f : float(value);
}

bool bone_frames(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                 const std::vector<Attachment>& attach, const Quat& root,
                 std::vector<Quat>& out) {
    if (!valid_skeleton(skeleton))
        return false;
    const std::size_t count = skeleton.size();
    if (!deltas.empty() && deltas.size() != count)
        return false;
    std::vector<int> parents;
    if (attach.empty()) {
        parents.assign(skeleton.parents.begin(), skeleton.parents.end());
    } else {
        parents = carried_parents(skeleton, attach);
        if (parents.empty())
            return false;
    }
    std::vector<BoneTransform> bind, posed;
    if (!solve_model(skeleton, {}, attach, bind) || !solve_model(skeleton, deltas, attach, posed))
        return false;
    const Quat base = quat_normalize(root);
    std::vector<Quat> frames(count);
    for (std::size_t i = 0; i < count; ++i) {
        const int parent = parents[i];
        if (parent < 0) {
            frames[i] = base;
            continue;
        }
        const Quat change = quat_multiply(posed[std::size_t(parent)].rotation,
                                          quat_conjugate(bind[std::size_t(parent)].rotation));
        frames[i] = quat_normalize(quat_multiply(base, change));
    }
    out.swap(frames);
    return true;
}

const Pose* PoseConfig::find(std::uint32_t uid) const noexcept {
    for (const auto& entry : entries)
        if (entry.uid == uid)
            return &entry.pose;
    return nullptr;
}

bool encode_clip_row(const ClipRef& clip, float out[3]) noexcept {
    if (!clip.active() || !out || !finite(clip.time) || clip.time < 0.0f ||
        clip.time > kClipMaxTime || !finite(clip.speed))
        return false;
    const long centi = std::lround(double(clip.speed) * 100.0);
    if (centi < 25 || centi > 200)
        return false;
    const std::uint32_t flags = (clip.loop ? kClipFlagLoop : 0u) |
                                (clip.in_place ? kClipFlagInPlace : 0u) |
                                (clip.paused ? kClipFlagPaused : 0u);
    out[0] = float((clip.id >> 16) | (flags << 16));
    out[1] = float((clip.id & 0xFFFFu) | (std::uint32_t(centi) << 16));
    out[2] = clip.time;
    return true;
}

bool decode_clip_row(const float value[3], ClipRef& out) noexcept {
    if (!value)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!finite(value[i]) || value[i] < 0.0f)
            return false;
    if (value[0] != std::floor(value[0]) || value[1] != std::floor(value[1]) ||
        value[0] >= float(1u << 19) || value[1] >= float(1u << 24) || value[2] > kClipMaxTime)
        return false;
    const auto high = std::uint32_t(value[0]);
    const auto low = std::uint32_t(value[1]);
    const std::uint32_t flags = high >> 16;
    const std::uint32_t centi = low >> 16;
    const std::uint32_t id = ((high & 0xFFFFu) << 16) | (low & 0xFFFFu);
    if (!id || centi < 25 || centi > 200 || flags > 7)
        return false;
    ClipRef clip;
    clip.id = id;
    clip.time = value[2];
    clip.speed = float(centi) / 100.0f;
    clip.loop = (flags & kClipFlagLoop) != 0;
    clip.in_place = (flags & kClipFlagInPlace) != 0;
    clip.paused = (flags & kClipFlagPaused) != 0;
    out = clip;
    return true;
}

namespace {
bool cloth_amount(float& value, float max) noexcept {
    if (!finite(value))
        return false;
    const long centi = std::lround(double(std::clamp(value, 0.0f, max)) * 100.0);
    value = float(centi) / 100.0f;
    return true;
}
}

bool normalize_cloth(ClothSettings& settings) noexcept {
    ClothSettings result = settings;
    if (!cloth_amount(result.stiffness, 1.0f) || !cloth_amount(result.damping, 1.0f) ||
        !cloth_amount(result.gravity, kClothStrengthMax) ||
        !cloth_amount(result.wind, kClothStrengthMax))
        return false;
    settings = result;
    return true;
}

bool encode_cloth_row(const ClothSettings& cloth, float out[3]) noexcept {
    ClothSettings c = cloth;
    if (!out || !normalize_cloth(c))
        return false;
    const auto centi = [](float v) { return std::uint32_t(std::lround(double(v) * 100.0)); };
    const std::uint32_t flags =
        (c.enabled ? kClothFlagEnabled : 0u) | (c.freeze ? kClothFlagFreeze : 0u) |
        (c.tails ? kClothFlagTails : 0u);
    out[0] = float(flags);
    out[1] = float(centi(c.stiffness) | (centi(c.damping) << 8));
    out[2] = float(centi(c.gravity) | (centi(c.wind) << 8));
    return true;
}

bool decode_cloth_row(const float value[3], ClothSettings& out) noexcept {
    if (!value)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!finite(value[i]) || value[i] < 0.0f || value[i] != std::floor(value[i]) ||
            value[i] >= float(1u << 16))
            return false;
    const auto flags = std::uint32_t(value[0]);
    const auto a = std::uint32_t(value[1]);
    const auto b = std::uint32_t(value[2]);
    const std::uint32_t stiffness = a & 0xFFu, damping = a >> 8;
    const std::uint32_t gravity = b & 0xFFu, wind = b >> 8;
    if (flags > (kClothFlagEnabled | kClothFlagFreeze | kClothFlagTails) || stiffness > 100 || damping > 100 ||
        gravity > 200 || wind > 200)
        return false;
    ClothSettings cloth;
    cloth.enabled = (flags & kClothFlagEnabled) != 0;
    cloth.freeze = (flags & kClothFlagFreeze) != 0;
    cloth.tails = (flags & kClothFlagTails) != 0;
    cloth.stiffness = float(stiffness) / 100.0f;
    cloth.damping = float(damping) / 100.0f;
    cloth.gravity = float(gravity) / 100.0f;
    cloth.wind = float(wind) / 100.0f;
    out = cloth;
    return true;
}

bool encode_detail_row(const Pose& pose, DetailGroup group, float out[3]) noexcept {
    const std::size_t first = std::size_t(group) * kDetailGroupSize;
    if (!out || first >= kDetailCount || pose.group_default(group))
        return false;
    std::uint32_t biased[kDetailGroupSize]{};
    for (std::size_t i = 0; i < kDetailGroupSize; ++i) {
        const int value = clamp_detail(Detail(first + i), float(pose.details[first + i]));
        biased[i] = std::uint32_t(value + kDetailBias);
    }
    out[0] = float(std::uint32_t(group) | biased[0] << 8 | biased[1] << 16);
    out[1] = float(biased[2] | biased[3] << 8 | biased[4] << 16);
    out[2] = float(biased[5] | biased[6] << 8 | biased[7] << 16);
    return true;
}

bool decode_detail_row(const float value[3], Pose& out, DetailGroup* group) noexcept {
    if (!value)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!finite(value[i]) || value[i] < 0.0f || value[i] != std::floor(value[i]) ||
            value[i] >= float(1u << 24))
            return false;
    const auto a = std::uint32_t(value[0]), b = std::uint32_t(value[1]),
               c = std::uint32_t(value[2]);
    const std::uint32_t g = a & 0xFFu;
    if (g >= kDetailGroups)
        return false;
    const std::uint32_t biased[kDetailGroupSize] = {(a >> 8) & 0xFFu, a >> 16,
                                                    b & 0xFFu,        (b >> 8) & 0xFFu,
                                                    b >> 16,          c & 0xFFu,
                                                    (c >> 8) & 0xFFu, c >> 16};
    std::int8_t decoded[kDetailGroupSize]{};
    const std::size_t first = std::size_t(g) * kDetailGroupSize;
    for (std::size_t i = 0; i < kDetailGroupSize; ++i) {
        const int v = int(biased[i]) - kDetailBias;
        const DetailInfo& info = detail_info(Detail(first + i));
        if (v < info.min || v > info.max)
            return false;
        decoded[i] = std::int8_t(v);
    }
    for (std::size_t i = 0; i < kDetailGroupSize; ++i)
        out.details[first + i] = decoded[i];
    if (group)
        *group = DetailGroup(g);
    return true;
}

BoneAngles quat_angles(const Quat& input) noexcept {
    const Quat q = quat_normalize(input);
    constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
    const double x = q.x, y = q.y, z = q.z, w = q.w;
    const double roll = std::atan2(2.0 * (w * x + y * z), 1.0 - 2.0 * (x * x + y * y));
    const double sin_pitch = std::clamp(2.0 * (w * y - z * x), -1.0, 1.0);
    const double pitch = std::asin(sin_pitch);
    const double yaw = std::atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y * y + z * z));
    BoneAngles out;
    out.pitch = float(pitch * kRadToDeg);
    out.yaw = float(yaw * kRadToDeg);
    out.roll = float(roll * kRadToDeg);
    for (float* v : {&out.pitch, &out.yaw, &out.roll})
        if (!finite(*v))
            *v = 0.0f;
    return out;
}

void local_rotations(const std::vector<std::int16_t>& parents,
                     const std::vector<BoneTransform>& model, std::vector<Quat>& out) {
    out.resize(model.size());
    for (std::size_t i = 0; i < model.size(); ++i) {
        const int parent = i < parents.size() ? parents[i] : -1;
        const Quat own = quat_normalize(model[i].rotation);
        out[i] = parent < 0 || std::size_t(parent) >= model.size()
                     ? own
                     : quat_normalize(quat_multiply(
                           quat_conjugate(quat_normalize(model[std::size_t(parent)].rotation)),
                           own));
    }
}

std::vector<BoneOverride> freeze_overrides(const Skeleton& base,
                                           const std::vector<BoneClass>& classes,
                                           const std::vector<Quat>& target_local,
                                           const std::vector<char>& skip, std::size_t cap,
                                           float min_deg) {
    std::vector<BoneOverride> out;
    const std::size_t count = base.size();
    if (!valid_skeleton(base) || target_local.size() != count || classes.size() != count ||
        (!skip.empty() && skip.size() != count))
        return out;
    std::vector<BoneTransform> bind;
    if (!solve_model(base, {}, bind) || bind.size() != count)
        return out;
    struct Candidate {
        int tier;
        float degrees;
        std::uint32_t key;
        BoneAngles angles;
    };
    std::vector<Candidate> candidates;
    constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;
    for (std::size_t i = 0; i < count; ++i) {
        if (!skip.empty() && skip[i])
            continue;
        const Quat local = quat_normalize(base.bind_local[i].rotation);
        const Quat target = quat_normalize(target_local[i]);
        Quat delta = quat_multiply(target, quat_conjugate(local));
        const int parent = base.parents[i];
        if (parent >= 0) {
            const Quat& bp = bind[std::size_t(parent)].rotation;
            delta = quat_multiply(bp, quat_multiply(delta, quat_conjugate(bp)));
        }
        delta = quat_normalize(delta);
        const float w = std::min(1.0f, std::fabs(delta.w));
        const float degrees = 2.0f * std::acos(w) * kRadToDeg;
        if (!finite(degrees) || degrees <= min_deg)
            continue;
        const BoneClass& c = classes[i];
        const int tier = c.role != Role::None ? 0 : c.helper ? 2 : 1;
        candidates.push_back({tier, degrees, bone_key(base.names[i]), quat_angles(delta)});
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate& a, const Candidate& b) {
                         return a.tier != b.tier ? a.tier < b.tier : a.degrees > b.degrees;
                     });
    for (const Candidate& c : candidates) {
        if (out.size() >= cap)
            break;
        bool duplicate = false;
        for (const BoneOverride& o : out)
            duplicate |= o.key == c.key;
        if (duplicate)
            continue;
        BoneAngles angles = c.angles;
        for (float* v : {&angles.pitch, &angles.yaw, &angles.roll})
            *v = std::clamp(*v, -kBoneAngleLimit, kBoneAngleLimit);
        if (angles.zero())
            continue;
        out.push_back({c.key, angles});
    }
    std::sort(out.begin(), out.end(),
              [](const BoneOverride& a, const BoneOverride& b) { return a.key < b.key; });
    return out;
}

bool encode_ik_row(const LimbIk& ik, std::uint32_t part, std::uint32_t& key,
                   float out[3]) noexcept {
    if (part == kIkPelvisPart) {
        const float z = quantize_pelvis(ik.pelvis_z);
        if (z == 0.0f && !ik.stretch)
            return false;
        key = kIkKey | (kIkPelvisPart << 16);
        out[0] = z;
        out[1] = 0.0f;
        out[2] = ik.stretch ? float(kIkFlagStretch) : 0.0f;
        return true;
    }
    if (part >= kLimbCount)
        return false;
    const LimbTarget& limb = ik.limbs[part];
    if (!limb.enabled)
        return false;
    const float limit =
        limb.target_space == IkSpace::World ? kIkWorldTargetLimit : kIkTargetLimit;
    for (float v : limb.target)
        if (!finite(v) || std::abs(v) > limit)
            return false;
    const long tenths = std::lround((double(quantize_ik_roll(limb.roll)) + kIkRollMax) * 10.0);
    key = kIkKey | (part << 16) | (std::uint32_t(tenths) << 19);
    for (int axis = 0; axis < 3; ++axis)
        out[axis] = limb.target[axis];
    return true;
}

bool decode_ik_row(std::uint32_t key, const float value[3], LimbIk& out) noexcept {
    if (!is_ik_key(key))
        return false;
    for (int axis = 0; axis < 3; ++axis)
        if (!finite(value[axis]))
            return false;
    const std::uint32_t part = (key >> 16) & 7u;
    const std::uint32_t tenths = key >> 19;
    if (part == kIkPelvisPart) {
        const float z = value[0];
        const float flags = value[2];
        if (tenths != 0 || out.pelvis_z != 0.0f || out.stretch || std::abs(z) > kPelvisMax ||
            quantize_pelvis(z) != z || value[1] != 0.0f ||
            (flags != 0.0f && flags != float(kIkFlagStretch)) || (z == 0.0f && flags == 0.0f))
            return false;
        out.pelvis_z = z == 0.0f ? 0.0f : z;
        out.stretch = flags != 0.0f;
        return true;
    }
    if (part >= kLimbCount || tenths > std::uint32_t(2.0f * kIkRollMax * 10.0f) ||
        out.limbs[part].enabled)
        return false;
    LimbTarget& limb = out.limbs[part];
    const float limit =
        limb.target_space == IkSpace::World ? kIkWorldTargetLimit : kIkTargetLimit;
    for (int axis = 0; axis < 3; ++axis)
        if (std::abs(value[axis]) > limit)
            return false;
    limb.enabled = true;
    limb.roll = quantize_ik_roll(float(tenths) / 10.0f - kIkRollMax);
    for (int axis = 0; axis < 3; ++axis)
        limb.target[axis] = value[axis];
    return true;
}

bool encode_ik_pole_row(const LimbIk& ik, std::uint32_t part, std::uint32_t& key,
                        float out[3]) noexcept {
    if (part >= kLimbCount || !out)
        return false;
    const LimbTarget& limb = ik.limbs[part];
    if (!limb.enabled || limb.pole_mode != PoleMode::Position)
        return false;
    const float limit =
        limb.pole_space == IkSpace::World ? kIkWorldTargetLimit : kIkTargetLimit;
    for (int axis = 0; axis < 3; ++axis) {
        if (!finite(limb.pole[axis]) || std::abs(limb.pole[axis]) > limit)
            return false;
        out[axis] = limb.pole[axis];
    }
    key = kIkPoleKeyBase + part;
    return true;
}

bool decode_ik_pole_row(std::uint32_t key, const float value[3], LimbIk& out) noexcept {
    if (!is_ik_pole_key(key) || !value)
        return false;
    const std::uint32_t part = key - kIkPoleKeyBase;
    LimbTarget& limb = out.limbs[part];
    if (limb.pole_mode == PoleMode::Position)
        return false;
    const float limit =
        limb.pole_space == IkSpace::World ? kIkWorldTargetLimit : kIkTargetLimit;
    for (int axis = 0; axis < 3; ++axis)
        if (!finite(value[axis]) || std::abs(value[axis]) > limit)
            return false;
    limb.pole_mode = PoleMode::Position;
    for (int axis = 0; axis < 3; ++axis)
        limb.pole[axis] = value[axis];
    return true;
}

bool encode_ik_space_row(const LimbIk& ik, std::uint32_t part, bool for_pole,
                         std::uint32_t self_uid, std::uint32_t& key, float out[3]) noexcept {
    if (part >= kLimbCount || !out)
        return false;
    const LimbTarget& limb = ik.limbs[part];
    if (!limb.enabled)
        return false;
    const IkSpace space = for_pole ? limb.pole_space : limb.target_space;
    const std::uint32_t uid = for_pole ? limb.pole_space_uid : limb.target_space_uid;
    const std::uint32_t bone = for_pole ? limb.pole_space_bone : limb.target_space_bone;
    if (space == IkSpace::Model || std::uint32_t(space) >= kIkSpaceCount)
        return false;
    std::uint32_t base = (for_pole ? kIkPoleSpaceKeyBase : kIkTargetSpaceKeyBase) + part;
    if (space == IkSpace::Object) {
        if (!uid || uid == self_uid)
            return false;
        if (bone != 0) {
            if (!is_bone_key(bone) || bone == kBoneKeyBit)
                return false;
            key = base | (std::uint32_t(space) << 16) | (((bone >> 24) & 0x7Fu) << 24);
            out[2] = float(bone & 0xFFFFFFu);
        } else {
            key = base | (std::uint32_t(space) << 16);
            out[2] = 0.0f;
        }
        out[0] = float(uid & 0xFFFFu);
        out[1] = float(uid >> 16);
        return true;
    }
    if (uid != 0 || bone != 0)
        return false;
    key = base | (std::uint32_t(space) << 16);
    out[0] = out[1] = out[2] = 0.0f;
    return true;
}

bool decode_ik_space_row(std::uint32_t key, const float value[3], std::uint32_t self_uid,
                         LimbIk& out) noexcept {
    const bool is_target = is_ik_target_space_key(key);
    const bool is_pole = is_ik_pole_space_key(key);
    if ((!is_target && !is_pole) || !value)
        return false;
    const std::uint32_t lo = key & 0xFFFFu;
    const std::uint32_t part = lo - (is_pole ? kIkPoleSpaceKeyBase : kIkTargetSpaceKeyBase);
    const std::uint32_t space_raw = (key >> 16) & 0xFFu;
    if (part >= kLimbCount || space_raw == 0u || space_raw >= kIkSpaceCount)
        return false;
    const IkSpace space = IkSpace(space_raw);
    LimbTarget& limb = out.limbs[part];
    IkSpace& dst_space = is_pole ? limb.pole_space : limb.target_space;
    std::uint32_t& dst_uid = is_pole ? limb.pole_space_uid : limb.target_space_uid;
    std::uint32_t& dst_bone = is_pole ? limb.pole_space_bone : limb.target_space_bone;
    if (dst_space != IkSpace::Model)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!finite(value[i]) || value[i] < 0.0f || value[i] != std::floor(value[i]))
            return false;
    if (space == IkSpace::Object) {
        if (value[0] > 65535.0f || value[1] > 65535.0f || value[2] > 16777215.0f)
            return false;
        const std::uint32_t uid = std::uint32_t(value[0]) | (std::uint32_t(value[1]) << 16);
        if (!uid || uid == self_uid)
            return false;
        const std::uint32_t bone_hi = (key >> 24) & 0x7Fu;
        const std::uint32_t bone_lo = std::uint32_t(value[2]);
        std::uint32_t bone = 0;
        if (bone_hi != 0u || bone_lo != 0u) {
            bone = kBoneKeyBit | (bone_hi << 24) | bone_lo;
            if (bone == kBoneKeyBit)
                return false;
        }
        dst_space = space;
        dst_uid = uid;
        dst_bone = bone;
        return true;
    }
    if ((key >> 24) != 0u || value[0] != 0.0f || value[1] != 0.0f || value[2] != 0.0f)
        return false;
    dst_space = space;
    dst_uid = 0;
    dst_bone = 0;
    return true;
}

bool encode_mesh_row(const MeshGroupMask& mesh, float out[3]) noexcept {
    if (!mesh.active)
        return false;
    out[0] = float(std::uint32_t(mesh.mask & 0xFFFFFFu));
    out[1] = float(std::uint32_t((mesh.mask >> 24) & 0xFFFFFFu));
    out[2] = float(std::uint32_t(mesh.mask >> 48) | kMeshGroupValid);
    return true;
}

bool decode_mesh_row(const float value[3], MeshGroupMask& out) noexcept {
    std::uint32_t words[3]{};
    for (int i = 0; i < 3; ++i) {
        const float v = value[i];
        if (!finite(v) || v < 0.0f || v != std::floor(v) || v >= 16777216.0f)
            return false;
        words[i] = std::uint32_t(v);
    }
    if ((words[2] & ~(kMeshGroupValid | 0xFFFFu)) || !(words[2] & kMeshGroupValid))
        return false;
    out.active = true;
    out.mask = std::uint64_t(words[0]) | (std::uint64_t(words[1]) << 24) |
               (std::uint64_t(words[2] & 0xFFFFu) << 48);
    return true;
}

bool encode_attach_row(const PropAttach& attach, std::uint32_t uid, std::uint32_t& key,
                       float out[3]) noexcept {
    if (!attach.active() || attach.parent == uid)
        return false;
    if (attach.bone) {
        if (!is_bone_key(attach.bone) || attach.bone == kBoneKeyBit)
            return false;
        key = kAttachKey | (kAttachBonePoint << 16) | (((attach.bone >> 24) & 0x7Fu) << 24);
        out[2] = float(attach.bone & 0xFFFFFFu);
    } else {
        if (attach.point >= AttachPoint::Count)
            return false;
        key = kAttachKey | (std::uint32_t(attach.point) << 16);
        out[2] = 0.0f;
    }
    out[0] = float(attach.parent & 0xFFFFu);
    out[1] = float(attach.parent >> 16);
    return true;
}

bool decode_attach_row(std::uint32_t key, const float value[3], std::uint32_t uid,
                       PropAttach& out) noexcept {
    if (!is_attach_key(key) || out.active())
        return false;
    const std::uint32_t point = (key >> 16) & 0xFFu;
    std::uint32_t bone = 0;
    if (point == kAttachBonePoint) {
        if (!finite(value[2]) || value[2] < 0.0f || value[2] > 16777215.0f ||
            value[2] != std::floor(value[2]))
            return false;
        bone = kBoneKeyBit | (((key >> 24) & 0x7Fu) << 24) | std::uint32_t(value[2]);
        if (bone == kBoneKeyBit)
            return false;
    } else if ((key >> 24) != 0 || point >= kAttachPointCount || value[2] != 0.0f) {
        return false;
    }
    for (int i = 0; i < 2; ++i)
        if (!finite(value[i]) || value[i] < 0.0f || value[i] > 65535.0f ||
            value[i] != std::floor(value[i]))
            return false;
    const std::uint32_t parent = std::uint32_t(value[0]) | (std::uint32_t(value[1]) << 16);
    if (!parent || parent == uid)
        return false;
    out.parent = parent;
    out.point = bone ? AttachPoint::HandR : AttachPoint(point);
    out.bone = bone;
    return true;
}

std::uint32_t encode_look_rows(const LookAim& aim, std::uint32_t uid, std::uint32_t keys[2],
                               float values[2][3]) noexcept {
    if (!keys || !values)
        return 0;
    if (aim.mode == LookMode::Object) {
        if (!aim.uid || aim.uid == uid)
            return 0;
        keys[0] = kLookTargetKey;
        values[0][0] = 1.0f;
        values[0][1] = float(aim.uid & 0xFFFFu);
        values[0][2] = float(aim.uid >> 16);
        return 1;
    }
    if (aim.mode == LookMode::Point) {
        for (float v : aim.point)
            if (!finite(v) || std::abs(v) > kLookPointLimit)
                return 0;
        keys[0] = kLookTargetKey;
        values[0][0] = 2.0f;
        values[0][1] = 0.0f;
        values[0][2] = 0.0f;
        keys[1] = kLookPointKey;
        for (int axis = 0; axis < 3; ++axis)
            values[1][axis] = aim.point[axis];
        return 2;
    }
    return 0;
}

bool decode_look_target_row(const float value[3], std::uint32_t uid, LookAim& out,
                            bool& point_pending) noexcept {
    if (!value || out.active() || point_pending)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!finite(value[i]) || value[i] < 0.0f || value[i] > 65535.0f ||
            value[i] != std::floor(value[i]))
            return false;
    if (value[0] == 1.0f) {
        const std::uint32_t target = std::uint32_t(value[1]) | (std::uint32_t(value[2]) << 16);
        if (!target || target == uid)
            return false;
        out = LookAim{};
        out.mode = LookMode::Object;
        out.uid = target;
        return true;
    }
    if (value[0] == 2.0f && value[1] == 0.0f && value[2] == 0.0f) {
        point_pending = true;
        return true;
    }
    return false;
}

bool decode_look_point_row(const float value[3], LookAim& out) noexcept {
    if (!value)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!finite(value[i]) || std::abs(value[i]) > kLookPointLimit)
            return false;
    out = LookAim{};
    out.mode = LookMode::Point;
    for (int i = 0; i < 3; ++i)
        out.point[i] = value[i];
    return true;
}

bool valid_look_target_request(const double pose[7]) noexcept {
    if (!pose)
        return false;
    for (int i = 0; i < 7; ++i)
        if (!std::isfinite(pose[i]))
            return false;
    if (pose[0] != double(kDetailLookTarget) || pose[1] != std::floor(pose[1]) || pose[1] < 0 ||
        pose[1] >= double(kLookModes) || (pose[5] != 0 && pose[5] != 1) || pose[6] != 0)
        return false;
    const auto mode = LookMode(std::uint8_t(pose[1]));
    if (mode == LookMode::Camera)
        return pose[2] == 0 && pose[3] == 0 && pose[4] == 0;
    if (mode == LookMode::Object)
        return pose[2] >= 1 && pose[2] <= 4294967295.0 && pose[2] == std::floor(pose[2]) &&
               pose[3] == 0 && pose[4] == 0;
    for (int i = 2; i < 5; ++i)
        if (std::abs(pose[i]) > double(kLookPointLimit))
            return false;
    return true;
}

double encode_attach_request(const AttachRequest& request) noexcept {
    if (request.index >= 64u || request.op >= 64u || request.parent >= 64u)
        return -1.0;
    return double(request.index) + 64.0 * double(request.op) + 4096.0 * double(request.parent) +
           262144.0 * double(request.target);
}

bool decode_attach_request(double value, AttachRequest& out) noexcept {
    if (!std::isfinite(value) || value < 0.0 || value != std::floor(value) ||
        value >= 262144.0 * 4294967296.0)
        return false;
    const auto packed = std::uint64_t(value);
    AttachRequest request;
    request.index = std::uint32_t(packed % 64u);
    request.op = std::uint32_t(packed / 64u % 64u);
    request.parent = std::uint32_t(packed / 4096u % 64u);
    request.target = std::uint32_t(packed / 262144u);
    if (request.op == kAttachOpDetach) {
        if (request.parent || request.target)
            return false;
    } else if (request.op == kAttachOpAttach) {
        const bool socket = request.target < kAttachPointCount;
        const bool bone = is_bone_key(request.target) && request.target != kBoneKeyBit;
        if ((!socket && !bone) || request.parent == request.index)
            return false;
    } else {
        return false;
    }
    out = request;
    return true;
}

bool decode(const RigWireBlock& block, PoseConfig& out) {
    const RigWireHeader& header = block.header;
    if (std::memcmp(header.magic, kWireMagic, sizeof(kWireMagic)) != 0 ||
        header.abi != kWireAbi || (header.sequence & 1u) || header.count > kWireMaxRows ||
        header.reserved != 0)
        return false;
    PoseConfig result;
    result.sequence = header.sequence;
    std::vector<std::uint32_t> pending_points;
    auto pending = [&pending_points](std::uint32_t uid) {
        return std::find(pending_points.begin(), pending_points.end(), uid) != pending_points.end();
    };
    for (std::uint32_t i = 0; i < header.count; ++i) {
        const RigWireRow& row = block.rows[i];
        const bool values_finite =
            finite(row.value[0]) && finite(row.value[1]) && finite(row.value[2]);
        if (!row.uid || !values_finite) {
            ++result.rejected;
            continue;
        }
        PoseEntry* entry = nullptr;
        for (auto& existing : result.entries)
            if (existing.uid == row.uid)
                entry = &existing;
        if (!entry) {
            result.entries.push_back(PoseEntry{row.uid, Pose{}});
            entry = &result.entries.back();
        }
        if (is_bone_key(row.key)) {
            bool in_range = true;
            for (float v : row.value)
                in_range &= std::abs(v) <= kBoneAngleLimit;
            if (!in_range || entry->pose.find(row.key)) {
                ++result.rejected;
                continue;
            }
            entry->pose.set_bone(row.key, {row.value[0], row.value[1], row.value[2]});
        } else if (row.key == kPresetKey) {
            const float id = row.value[0];
            if (id != std::floor(id) || id < 0.0f || id >= float(Preset::Count) ||
                row.value[1] != 0.0f || row.value[2] != 0.0f ||
                entry->pose.preset != Preset::Bind) {
                ++result.rejected;
                continue;
            }
            entry->pose.preset = Preset(std::uint8_t(id));
        } else if (row.key == kClipKey) {
            ClipRef clip;
            if (entry->pose.clip.active() || !decode_clip_row(row.value, clip)) {
                ++result.rejected;
                continue;
            }
            entry->pose.clip = clip;
        } else if (row.key == kClothKey) {
            ClothSettings cloth;
            if (!entry->pose.cloth.is_default() || !decode_cloth_row(row.value, cloth) ||
                cloth.is_default()) {
                ++result.rejected;
                continue;
            }
            entry->pose.cloth = cloth;
        } else if (row.key == kDetailKey) {
            Pose decoded;
            DetailGroup group{};
            if (!decode_detail_row(row.value, decoded, &group) || decoded.group_default(group) ||
                !entry->pose.group_default(group)) {
                ++result.rejected;
                continue;
            }
            const std::size_t first = std::size_t(group) * kDetailGroupSize;
            for (std::size_t d = first; d < first + kDetailGroupSize; ++d)
                entry->pose.details[d] = decoded.details[d];
        } else if (is_ik_key(row.key)) {
            if (!decode_ik_row(row.key, row.value, entry->pose.ik)) {
                ++result.rejected;
                continue;
            }
        } else if (is_ik_pole_key(row.key)) {
            if (!decode_ik_pole_row(row.key, row.value, entry->pose.ik)) {
                ++result.rejected;
                continue;
            }
        } else if (is_ik_target_space_key(row.key) || is_ik_pole_space_key(row.key)) {
            if (!decode_ik_space_row(row.key, row.value, row.uid, entry->pose.ik)) {
                ++result.rejected;
                continue;
            }
        } else if (row.key == kMeshGroupKey) {
            MeshGroupMask mesh;
            if (entry->pose.mesh.active || !decode_mesh_row(row.value, mesh)) {
                ++result.rejected;
                continue;
            }
            entry->pose.mesh = mesh;
        } else if (is_attach_key(row.key)) {
            if (!decode_attach_row(row.key, row.value, row.uid, entry->pose.attach)) {
                ++result.rejected;
                continue;
            }
        } else if (row.key == kLookTargetKey) {
            bool waits = pending(row.uid);
            if (!decode_look_target_row(row.value, row.uid, entry->pose.look_aim, waits)) {
                ++result.rejected;
                continue;
            }
            if (waits)
                pending_points.push_back(row.uid);
        } else if (row.key == kLookPointKey) {
            if (!pending(row.uid) || !decode_look_point_row(row.value, entry->pose.look_aim)) {
                ++result.rejected;
                continue;
            }
            pending_points.erase(std::find(pending_points.begin(), pending_points.end(), row.uid));
        } else if (row.key == kRootPositionKey || row.key == kRootRotationKey) {
            const bool position = row.key == kRootPositionKey;
            std::array<float, 3>& into = position ? entry->pose.root_pos : entry->pose.root_rot;
            const bool taken = into[0] != 0.0f || into[1] != 0.0f || into[2] != 0.0f;
            if (taken || !decode_root_row(row.value,
                                          position ? kRootPositionLimit : kRootAngleLimit, into)) {
                ++result.rejected;
                continue;
            }
        } else if (row.key < kControlCount) {
            const Control control = Control(row.key);
            const ControlInfo& info = control_info(control);
            if (row.value[0] < info.min_deg || row.value[0] > info.max_deg ||
                row.value[1] != 0.0f || row.value[2] != 0.0f) {
                ++result.rejected;
                continue;
            }
            entry->pose.controls[row.key] = row.value[0];
        } else {
            ++result.rejected;
        }
    }
    result.rejected += std::uint32_t(pending_points.size());
    result.entries.erase(std::remove_if(result.entries.begin(), result.entries.end(),
                                        [](const PoseEntry& e) { return e.pose.empty(); }),
                         result.entries.end());
    out = std::move(result);
    return true;
}

}
