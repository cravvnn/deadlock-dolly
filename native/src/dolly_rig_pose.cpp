#include "dolly_rig_pose.hpp"

#include "dolly_rig_presets_generated.hpp"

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

// Lowercased '_' tokens (at most 12; longer names keep their first 12).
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

// Region a name states on its own, or Count when it must inherit.
Region named_region(const Tokens& tokens, Side side) noexcept {
    static constexpr std::string_view kFace[] = {
        "eye",     "eyes",      "jaw",     "jawbone", "jawline", "lip",      "lips",    "brow",
        "cheek",   "cheekbone", "nose",    "nostril", "tongue",  "teeth",    "ear",     "chin",
        "mouth",   "lid",       "squint",  "forehead", "temple", "philtrum", "nasolabial",
        "glasses", "aboveeye",  "nosebridge", "throat", "hair",  "face"};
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

}  // namespace

// ----- math ------------------------------------------------------------------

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
    // v' = v + 2w (u x v) + 2 u x (u x v)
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

// ----- skeleton --------------------------------------------------------------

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

// ----- classification ----------------------------------------------------------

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
    if (!extra && !result.helper) {
        Role role = Role::None;
        if (any_of(base, {"pelvis", "hips", "hip"}))
            role = Role::Pelvis;
        else if (base == "spine")
            role = Role::Spine;
        else if (base == "neck")
            role = Role::Neck;
        else if (base == "head")
            role = Role::Head;
        else if (any_of(base, {"clavicle", "clav", "collar"}))
            role = Role::Clavicle;
        else if (any_of(base, {"arm_upper", "upperarm", "upper_arm"}))
            role = Role::ArmUpper;
        else if (any_of(base, {"arm_lower", "lowerarm", "lower_arm", "forearm"}))
            role = Role::ArmLower;
        else if (base == "hand")
            role = Role::Hand;
        else if (any_of(base, {"leg_upper", "thigh", "upperleg", "upper_leg"}))
            role = Role::LegUpper;
        else if (any_of(base, {"leg_lower", "calf", "shin", "lowerleg", "lower_leg"}))
            role = Role::LegLower;
        else if (any_of(base, {"ankle", "foot"}))
            role = Role::Ankle;
        else if (any_of(base, {"ball", "toe"}))
            role = Role::Ball;
        const bool sided = role == Role::Clavicle || role == Role::ArmUpper ||
                           role == Role::ArmLower || role == Role::Hand ||
                           role == Role::LegUpper || role == Role::LegLower ||
                           role == Role::Ankle || role == Role::Ball;
        if (sided && result.side == Side::Center)
            role = Role::None;
        result.role = role;
        result.chain = chain;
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
    // Twist / helper copies of a core limb bone ("arm_upper_L_TWIST1") keep
    // the limb's region.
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
    const Region named = named_region(tokens, result.side);
    result.region = named == Region::Count ? Region::Count : named;
    if (result.region == Region::Count && result.helper)
        result.region = Region::Other;
    return result;
}

std::vector<BoneClass> classify(const Skeleton& skeleton) {
    const std::size_t count = skeleton.names.size();
    std::vector<BoneClass> classes(count);
    for (std::size_t i = 0; i < count; ++i) {
        classes[i] = classify_name(skeleton.names[i]);
        if (classes[i].region != Region::Count)
            continue;
        const int parent = i < skeleton.parents.size() ? skeleton.parents[i] : -1;
        if (parent >= 0 && std::size_t(parent) < i) {
            classes[i].region = classes[std::size_t(parent)].region;
            if (classes[i].side == Side::Center)
                classes[i].side = classes[std::size_t(parent)].side;
        } else {
            classes[i].region = Region::Other;
        }
    }
    return classes;
}

bool RigMap::riggable() const noexcept {
    const bool body = head >= 0 || !spine.empty();
    const bool limb = arm_upper[0] >= 0 || arm_upper[1] >= 0 || leg_upper[0] >= 0 ||
                      leg_upper[1] >= 0;
    return body && limb;
}

RigMap build_rig_map(const Skeleton& skeleton, const std::vector<BoneClass>& classes) {
    RigMap map;
    const std::size_t count = std::min(skeleton.names.size(), classes.size());
    std::vector<std::pair<int, int>> spine, neck;
    auto pick = [](int (&slot)[2], Side side, int index) {
        const int s = side == Side::Left ? 0 : side == Side::Right ? 1 : -1;
        if (s >= 0 && slot[s] < 0)
            slot[s] = index;
    };
    for (std::size_t i = 0; i < count; ++i) {
        const BoneClass& c = classes[i];
        const int index = int(i);
        switch (c.role) {
        case Role::Pelvis:
            if (map.pelvis < 0)
                map.pelvis = index;
            break;
        case Role::Spine:
            spine.emplace_back(c.chain, index);
            break;
        case Role::Neck:
            neck.emplace_back(c.chain, index);
            break;
        case Role::Head:
            if (map.head < 0)
                map.head = index;
            break;
        case Role::Clavicle:
            pick(map.clavicle, c.side, index);
            break;
        case Role::ArmUpper:
            pick(map.arm_upper, c.side, index);
            break;
        case Role::ArmLower:
            pick(map.arm_lower, c.side, index);
            break;
        case Role::Hand:
            pick(map.hand, c.side, index);
            break;
        case Role::LegUpper:
            pick(map.leg_upper, c.side, index);
            break;
        case Role::LegLower:
            pick(map.leg_lower, c.side, index);
            break;
        case Role::Ankle:
            pick(map.ankle, c.side, index);
            break;
        case Role::Ball:
            pick(map.ball, c.side, index);
            break;
        default:
            break;
        }
    }
    std::sort(spine.begin(), spine.end());
    std::sort(neck.begin(), neck.end());
    for (auto& entry : spine)
        map.spine.push_back(entry.second);
    for (auto& entry : neck)
        map.neck.push_back(entry.second);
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
    set(Control::SpineBend, !map.spine.empty());
    set(Control::SpineTwist, !map.spine.empty());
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

// ----- controls ------------------------------------------------------------------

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

// ----- pose ------------------------------------------------------------------------

std::uint32_t bone_key(std::string_view name) noexcept {
    std::uint32_t hash = 2166136261u;
    for (char c : name) {
        hash ^= std::uint8_t(lower(c));
        hash *= 16777619u;
    }
    return hash | kBoneKeyBit;
}

bool Pose::edited() const noexcept {
    for (float value : controls)
        if (value != 0.0f)
            return true;
    return !bones.empty();
}

bool Pose::empty() const noexcept { return preset == Preset::Bind && !edited(); }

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

// Bend axis that swings `from -> to` toward `target` (model space, bind pose):
// rotating a direction d about d x t moves d toward t.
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

// The first child of `bone` that is a core role, else its first child.
int child_of(const Skeleton& skeleton, int bone, int preferred) {
    if (preferred >= 0 && std::size_t(preferred) < skeleton.parents.size() &&
        skeleton.parents[std::size_t(preferred)] == bone)
        return preferred;
    for (std::size_t i = 0; i < skeleton.parents.size(); ++i)
        if (skeleton.parents[i] == bone)
            return int(i);
    return -1;
}

}  // namespace

std::vector<Quat> pose_deltas(const Skeleton& skeleton, const RigMap& map, const Pose& pose) {
    std::vector<Quat> deltas(skeleton.size());
    if (!valid_skeleton(skeleton))
        return deltas;
    std::vector<BoneTransform> bind;
    solve_model(skeleton, {}, bind);
    const auto value = [&pose](Control control) {
        return clamp_control(control, pose.controls[std::size_t(control)]);
    };
    static constexpr float kX[3] = {1, 0, 0}, kNegX[3] = {-1, 0, 0};
    static constexpr float kY[3] = {0, 1, 0}, kNegY[3] = {0, -1, 0};
    static constexpr float kZ[3] = {0, 0, 1};

    // Head and neck: the head carries 60%, the neck chain shares 40%.
    const auto head_split = [&](const float axis[3], float degrees) {
        if (degrees == 0.0f)
            return;
        const bool neck = !map.neck.empty();
        const bool head = map.head >= 0;
        const float head_part = head ? (neck ? 0.6f : 1.0f) : 0.0f;
        if (head)
            apply_axis(deltas, map.head, axis, degrees * head_part);
        if (neck) {
            const float each = degrees * (1.0f - head_part) / float(map.neck.size());
            for (int bone : map.neck)
                apply_axis(deltas, bone, axis, each);
        }
    };
    head_split(kZ, value(Control::HeadYaw));
    head_split(kY, value(Control::HeadPitch));

    if (!map.spine.empty()) {
        const float n = float(map.spine.size());
        for (int bone : map.spine) {
            apply_axis(deltas, bone, kZ, value(Control::SpineTwist) / n);
            apply_axis(deltas, bone, kY, value(Control::SpineBend) / n);
        }
    }

    for (int side = 0; side < 2; ++side) {
        const Control raise = side == 0 ? Control::ArmRaiseL : Control::ArmRaiseR;
        const Control swing = side == 0 ? Control::ArmSwingL : Control::ArmSwingR;
        const Control elbow = side == 0 ? Control::ElbowL : Control::ElbowR;
        const Control stride = side == 0 ? Control::LegStrideL : Control::LegStrideR;
        const Control knee = side == 0 ? Control::KneeL : Control::KneeR;
        // Raise lifts the arm out to its side (abduction about +/-X); swing
        // brings it forward (about -Y). Raise is applied first.
        apply_axis(deltas, map.arm_upper[side], side == 0 ? kX : kNegX, value(raise));
        apply_axis(deltas, map.arm_upper[side], kNegY, value(swing));
        if (map.arm_lower[side] >= 0) {
            static constexpr float kForward[3] = {1, 0, 0};
            float axis[3]{};
            const int to = child_of(skeleton, map.arm_lower[side], map.hand[side]);
            bend_axis(bind, map.arm_lower[side], to, kForward, kNegY, axis);
            apply_axis(deltas, map.arm_lower[side], axis, value(elbow));
        }
        apply_axis(deltas, map.leg_upper[side], kNegY, value(stride));
        if (map.leg_lower[side] >= 0) {
            static constexpr float kBack[3] = {-1, 0, 0};
            float axis[3]{};
            const int to = child_of(skeleton, map.leg_lower[side], map.ankle[side]);
            bend_axis(bind, map.leg_lower[side], to, kBack, kY, axis);
            apply_axis(deltas, map.leg_lower[side], axis, value(knee));
        }
    }

    // Deep tier last: a bone override composes on top of the quick pose.
    if (!pose.bones.empty()) {
        for (std::size_t i = 0; i < skeleton.size(); ++i) {
            const BoneAngles* angles = pose.find(bone_key(skeleton.names[i]));
            if (angles && !angles->zero())
                apply(deltas, int(i), angles_quat(*angles));
        }
    }
    return deltas;
}

namespace {

// Uniform-scale CTransform inverse: concat(inverse(t), t) is the identity.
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
    // Every chain must reach a root within `count` steps.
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

}  // namespace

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
            // Delta about the bind-pose model axes carried by the posed parent:
            // local' = inv(bindParent) * delta * bindParent * local.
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
        // Parents first: a carrier may come after the bone it carries.
        chain.clear();
        for (int at = int(i); at >= 0 && !done[std::size_t(at)]; at = parents[std::size_t(at)])
            chain.push_back(at);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            solve(std::size_t(*it));
    }
    out.swap(posed);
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

// ----- idle presets ----------------------------------------------------------------

const PresetEntry* idle_presets(std::size_t& count) noexcept {
    count = generated::kIdlePresetCount;
    return generated::kIdlePresets;
}

const PresetBone* preset_bones(const PresetEntry& entry) noexcept {
    constexpr std::size_t total = sizeof(generated::kIdleBones) / sizeof(generated::kIdleBones[0]);
    if (std::size_t(entry.first) + entry.count > total)
        return nullptr;
    return generated::kIdleBones + entry.first;
}

const PresetAttach* preset_attachments(const PresetEntry& entry) noexcept {
    if (!entry.attach_count ||
        std::size_t(entry.attach_first) + entry.attach_count > generated::kIdleAttachCount)
        return nullptr;
    return generated::kIdleAttach + entry.attach_first;
}

const PresetEntry* find_idle_preset(std::string_view model) noexcept {
    // Normalize: forward slashes, lowercase, drop a compiled "_c" suffix.
    char path[256];
    if (model.size() >= 2 && model[model.size() - 2] == '_' &&
        lower(model[model.size() - 1]) == 'c')
        model.remove_suffix(2);
    if (model.empty() || model.size() >= sizeof(path))
        return nullptr;
    for (std::size_t i = 0; i < model.size(); ++i) {
        const char c = model[i];
        if (c == '\0')
            return nullptr;
        path[i] = c == '\\' ? '/' : lower(c);
    }
    const std::string_view key(path, model.size());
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
        // A pair that repeats a bone, lands in its own subtree or closes a loop
        // with an earlier pair is dropped; the earlier ones stay.
        if (carried_parents(idle, out).empty())
            out.pop_back();
    }
    return out;
}

// ----- posed bounds ---------------------------------------------------------------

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

// ----- viewport handles -----------------------------------------------------------

std::vector<int> handle_bones(const std::vector<BoneClass>& classes, Region region,
                              std::size_t cap) {
    std::vector<int> picked, plain, helpers;
    const bool all = region == Region::Count;
    for (std::size_t bone = 0; bone < classes.size(); ++bone) {
        const BoneClass& cls = classes[bone];
        const bool role = cls.role != Role::None && !cls.helper;
        if (all) {
            if (role)
                picked.push_back(int(bone));
            continue;
        }
        if (cls.region != region || (cls.helper && region != Region::Other))
            continue;
        (role ? picked : cls.helper ? helpers : plain).push_back(int(bone));
    }
    // Role bones first, then plain bones, then (under Other) helpers.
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

// ----- wire ---------------------------------------------------------------------------

const Pose* PoseConfig::find(std::uint32_t uid) const noexcept {
    for (const auto& entry : entries)
        if (entry.uid == uid)
            return &entry.pose;
    return nullptr;
}

bool decode(const RigWireBlock& block, PoseConfig& out) {
    const RigWireHeader& header = block.header;
    if (std::memcmp(header.magic, kWireMagic, sizeof(kWireMagic)) != 0 ||
        header.abi != kWireAbi || (header.sequence & 1u) || header.count > kWireMaxRows ||
        header.reserved != 0)
        return false;
    PoseConfig result;
    result.sequence = header.sequence;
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
    // Drop entries whose every row was rejected or zero.
    result.entries.erase(std::remove_if(result.entries.begin(), result.entries.end(),
                                        [](const PoseEntry& e) { return e.pose.empty(); }),
                         result.entries.end());
    out = std::move(result);
    return true;
}

}  // namespace dolly::rig
