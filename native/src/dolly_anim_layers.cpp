#include "dolly_anim_layers.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace dolly::anim_layers {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;

float clamp01(float v) noexcept {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

float lerp_f(float a, float b, float u) noexcept {
    return a + (b - a) * u;
}

float eval_ease(std::uint32_t word, float u) noexcept {
    u = clamp01(u);
    if ((word & anim::kEasingBezier) != 0u) {
        const float x1 = float(word & 0x7Fu) / 127.0f;
        const float y1 = float(int((word >> 7) & 0xFFu) - 64) / 127.0f;
        const float x2 = float((word >> 15) & 0x7Fu) / 127.0f;
        const float y2 = float(int((word >> 22) & 0xFFu) - 64) / 127.0f;
        float t = u;
        for (int iter = 0; iter < 6; ++iter) {
            const float mt = 1.0f - t;
            const float x = 3.0f * mt * mt * t * x1 + 3.0f * mt * t * t * x2 + t * t * t;
            const float dx =
                3.0f * mt * mt * x1 + 6.0f * mt * t * (x2 - x1) + 3.0f * t * t * (1.0f - x2);
            if (std::abs(dx) < 1e-5f)
                break;
            t = clamp01(t - (x - u) / dx);
        }
        const float mt = 1.0f - t;
        return 3.0f * mt * mt * t * y1 + 3.0f * mt * t * t * y2 + t * t * t;
    }
    const std::uint32_t preset = word & 0x3u;
    if (preset == 2u) // Step
        return u >= 1.0f ? 1.0f : 0.0f;
    if (preset == 1u) // Smooth
        return u * u * (3.0f - 2.0f * u);
    return u; // Linear
}

rig::Quat normalize_q(const rig::Quat& q) noexcept {
    const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(len > 1e-12f))
        return rig::Quat{0.0f, 0.0f, 0.0f, 1.0f};
    return rig::Quat{q.x / len, q.y / len, q.z / len, q.w / len};
}

bool decode_pose_rows(const anim::WirePoseRow* rows, std::uint32_t count,
                      rig::RigWireBlock& scratch, rig::Pose& out) {
    if (count > anim::kMaxRowsPerKey)
        return false;
    std::memset(&scratch.header, 0, sizeof(scratch.header));
    std::memcpy(scratch.header.magic, rig::kWireMagic, sizeof(rig::kWireMagic));
    scratch.header.sequence = 2;
    scratch.header.abi = rig::kWireAbi;
    scratch.header.count = count;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t key = rows[i].key;
        if (key == rig::kPresetKey || key == rig::kClipKey || key == rig::kMeshGroupKey ||
            rig::is_attach_key(key) || key == rig::kLookTargetKey || key == rig::kLookPointKey)
            return false;
        scratch.rows[i].uid = 1;
        scratch.rows[i].key = key;
        std::memcpy(scratch.rows[i].value, rows[i].value, sizeof(scratch.rows[i].value));
    }
    rig::PoseConfig config;
    if (!rig::decode(scratch, config) || config.rejected)
        return false;
    out = config.entries.empty() ? rig::Pose{} : std::move(config.entries.front().pose);
    return true;
}

rig::BoneOverride* find_or_add_bone(rig::Pose& pose, std::uint32_t bone_key_val) {
    for (auto& b : pose.bones) {
        if (b.key == bone_key_val)
            return &b;
    }
    rig::BoneOverride created{};
    created.key = bone_key_val;
    pose.bones.push_back(created);
    return &pose.bones.back();
}

const rig::BoneOverride* find_bone(const rig::Pose& pose, std::uint32_t bone_key_val) noexcept {
    for (const auto& b : pose.bones) {
        if (b.key == bone_key_val)
            return &b;
    }
    return nullptr;
}

bool bone_allowed_by_mask(LayerMask mask, std::uint32_t bone_key_val,
                          const rig::Skeleton* skeleton,
                          const std::vector<rig::BoneClass>* classes) noexcept {
    if (mask == LayerMask::Full)
        return true;
    if (mask == LayerMask::Face)
        return false;
    if (!skeleton || !classes || classes->size() != skeleton->size())
        return true;
    for (std::size_t i = 0; i < skeleton->size(); ++i) {
        if (rig::bone_key(skeleton->names[i]) == bone_key_val) {
            return mask_allows_region(mask, (*classes)[i].region, (*classes)[i].role);
        }
    }
    return true;
}

bool mask_allows_detail(LayerMask mask, std::size_t detail_index) noexcept {
    const std::size_t group = detail_index / rig::kDetailGroupSize;
    switch (rig::DetailGroup(group)) {
    case rig::DetailGroup::Hands:
        return mask_allows_hands(mask);
    case rig::DetailGroup::Face:
    case rig::DetailGroup::FaceExpr:
    case rig::DetailGroup::FaceLR:
        return mask_allows_face(mask);
    case rig::DetailGroup::Extras:
        return mask_allows_extras(mask);
    default:
        return mask == LayerMask::Full;
    }
}

void interpolate_pose(const rig::Pose& a, const rig::Pose& b, float u, rig::Pose& out) {
    out = a;
    for (std::size_t i = 0; i < rig::kControlCount; ++i)
        out.controls[i] = rig::clamp_control(rig::Control(i), lerp_f(a.controls[i], b.controls[i], u));
    for (std::size_t i = 0; i < rig::kDetailCount; ++i) {
        const float v = lerp_f(float(a.details[i]), float(b.details[i]), u);
        out.details[i] = std::int8_t(rig::clamp_detail(rig::Detail(i), v));
    }
    for (int i = 0; i < 3; ++i) {
        out.root_pos[i] = std::clamp(lerp_f(a.root_pos[i], b.root_pos[i], u),
                                     -rig::kRootPositionLimit, rig::kRootPositionLimit);
        out.root_rot[i] = std::clamp(lerp_f(a.root_rot[i], b.root_rot[i], u),
                                     -rig::kRootAngleLimit, rig::kRootAngleLimit);
    }

    // Union of bone overrides, interpolated via SO(3) slerp.
    std::vector<std::uint32_t> keys;
    keys.reserve(a.bones.size() + b.bones.size());
    for (const auto& bo : a.bones)
        keys.push_back(bo.key);
    for (const auto& bo : b.bones) {
        if (std::find(keys.begin(), keys.end(), bo.key) == keys.end())
            keys.push_back(bo.key);
    }
    out.bones.clear();
    out.bones.reserve(keys.size());
    for (std::uint32_t k : keys) {
        const auto* ba = find_bone(a, k);
        const auto* bb = find_bone(b, k);
        const rig::Quat qa =
            ba ? euler_deg_to_quat(ba->angles.pitch, ba->angles.yaw, ba->angles.roll) : rig::Quat{};
        const rig::Quat qb =
            bb ? euler_deg_to_quat(bb->angles.pitch, bb->angles.yaw, bb->angles.roll) : rig::Quat{};
        const rig::Quat q = quat_slerp(qa, qb, u);
        rig::BoneOverride blended{};
        blended.key = k;
        quat_to_euler_deg(q, blended.angles.pitch, blended.angles.yaw, blended.angles.roll);
        if (std::abs(blended.angles.pitch) > 1e-4f || std::abs(blended.angles.yaw) > 1e-4f ||
            std::abs(blended.angles.roll) > 1e-4f) {
            out.bones.push_back(blended);
        }
    }
}

} // namespace

rig::Quat quat_mul(const rig::Quat& a, const rig::Quat& b) noexcept {
    return normalize_q(rig::Quat{
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    });
}

rig::Quat quat_slerp(const rig::Quat& a_in, const rig::Quat& b_in, float u) noexcept {
    u = clamp01(u);
    rig::Quat a = normalize_q(a_in);
    rig::Quat b = normalize_q(b_in);
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0.0f) {
        d = -d;
        b = rig::Quat{-b.x, -b.y, -b.z, -b.w};
    }
    if (d > 0.9995f) {
        return normalize_q(rig::Quat{
            lerp_f(a.x, b.x, u), lerp_f(a.y, b.y, u), lerp_f(a.z, b.z, u), lerp_f(a.w, b.w, u)});
    }
    const float theta = std::acos(std::clamp(d, -1.0f, 1.0f));
    const float sin_t = std::sin(theta);
    const float w0 = std::sin((1.0f - u) * theta) / sin_t;
    const float w1 = std::sin(u * theta) / sin_t;
    return normalize_q(rig::Quat{
        a.x * w0 + b.x * w1, a.y * w0 + b.y * w1, a.z * w0 + b.z * w1, a.w * w0 + b.w * w1});
}

// Source 2 convention (matches dolly_rig_pose.hpp): roll (+X), pitch (+Y), yaw (+Z): q = qZ * qY * qX.
rig::Quat euler_deg_to_quat(float pitch_deg, float yaw_deg, float roll_deg) noexcept {
    const float hp = 0.5f * pitch_deg * kDegToRad;
    const float hy = 0.5f * yaw_deg * kDegToRad;
    const float hr = 0.5f * roll_deg * kDegToRad;
    const float cp = std::cos(hp), sp = std::sin(hp);
    const float cy = std::cos(hy), sy = std::sin(hy);
    const float cr = std::cos(hr), sr = std::sin(hr);
    return normalize_q(rig::Quat{
        cy * cp * sr - sy * sp * cr,
        cy * sp * cr + sy * cp * sr,
        sy * cp * cr - cy * sp * sr,
        cy * cp * cr + sy * sp * sr,
    });
}

void quat_to_euler_deg(const rig::Quat& q_in, float& pitch_deg, float& yaw_deg,
                       float& roll_deg) noexcept {
    const rig::Quat q = normalize_q(q_in);
    const float sinr_cosp = 2.0f * (q.w * q.x + q.y * q.z);
    const float cosr_cosp = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);
    roll_deg = std::atan2(sinr_cosp, cosr_cosp) * kRadToDeg;

    const float sinp = 2.0f * (q.w * q.y - q.z * q.x);
    if (std::abs(sinp) >= 1.0f)
        pitch_deg = std::copysign(90.0f, sinp);
    else
        pitch_deg = std::asin(sinp) * kRadToDeg;

    const float siny_cosp = 2.0f * (q.w * q.z + q.x * q.y);
    const float cosy_cosp = 1.0f - 2.0f * (q.y * q.y + q.z * q.z);
    yaw_deg = std::atan2(siny_cosp, cosy_cosp) * kRadToDeg;
}

bool LayerStack::has_layers(std::uint32_t uid) const noexcept {
    for (const auto& l : layers)
        if (l.uid == uid)
            return true;
    return false;
}

const Layer* LayerStack::active_layer(std::uint32_t uid) const noexcept {
    for (const auto& l : layers)
        if (l.uid == uid && l.active)
            return &l;
    return nullptr;
}

const Layer* LayerStack::find_layer(std::uint32_t uid, std::uint32_t layer_id) const noexcept {
    for (const auto& l : layers)
        if (l.uid == uid && l.layer_id == layer_id)
            return &l;
    return nullptr;
}

bool decode(const WireBlock& block, LayerStack& out) {
    const WireHeader& h = block.header;
    if (std::memcmp(h.magic, kWireMagic, sizeof(kWireMagic)) != 0 || h.abi != kWireAbi ||
        (h.sequence & 1u) != 0u || h.layer_count > kMaxLayers ||
        h.weight_key_count > kMaxWeightKeys || h.pose_key_count > kMaxPoseKeys ||
        h.pose_row_count > kMaxPoseRows)
        return false;

    LayerStack result;
    result.sequence = h.sequence;
    auto scratch = std::make_unique<rig::RigWireBlock>();

    for (std::uint32_t i = 0; i < h.layer_count; ++i) {
        const LayerWireDesc& d = block.layers[i];
        const std::uint32_t mask_raw = (d.flags & kLayerMaskBits) >> kLayerMaskShift;
        if (!d.layer_id || !d.uid || (d.flags & ~kLayerFlagsValid) != 0u ||
            mask_raw >= std::uint32_t(LayerMask::Count) || !std::isfinite(d.weight) ||
            d.weight < 0.0f || d.weight > 1.0f ||
            d.first_weight_key + d.weight_key_count > h.weight_key_count ||
            d.first_pose_key + d.pose_key_count > h.pose_key_count) {
            ++result.rejected;
            continue;
        }
        Layer layer;
        layer.layer_id = d.layer_id;
        layer.uid = d.uid;
        layer.mode = (d.flags & kLayerAdditive) ? LayerMode::Additive : LayerMode::Override;
        layer.mask = LayerMask(mask_raw);
        layer.muted = (d.flags & kLayerMuted) != 0u;
        layer.solo = (d.flags & kLayerSolo) != 0u;
        layer.locked = (d.flags & kLayerLocked) != 0u;
        layer.active = (d.flags & kLayerActive) != 0u;
        layer.order = d.order;
        layer.weight = d.weight;
        std::size_t nlen = 0;
        while (nlen < kNameBytes && d.name[nlen] != '\0')
            ++nlen;
        layer.name.assign(d.name, nlen);
        if (layer.name.empty())
            layer.name = "Layer";

        layer.weight_keys.reserve(d.weight_key_count);
        for (std::uint32_t wi = 0; wi < d.weight_key_count; ++wi) {
            const WeightKeyWire& wk = block.weight_keys[d.first_weight_key + wi];
            if (!std::isfinite(wk.time) || wk.time < 0.0f || !std::isfinite(wk.weight)) {
                ++result.rejected;
                continue;
            }
            layer.weight_keys.push_back(WeightKey{wk.time, clamp01(wk.weight), wk.easing});
        }
        std::sort(layer.weight_keys.begin(), layer.weight_keys.end(),
                  [](const WeightKey& a, const WeightKey& b) { return a.time < b.time; });

        layer.pose_keys.reserve(d.pose_key_count);
        for (std::uint32_t pi = 0; pi < d.pose_key_count; ++pi) {
            const PoseKeyWire& pk = block.pose_keys[d.first_pose_key + pi];
            if (!std::isfinite(pk.time) || pk.time < 0.0f ||
                pk.first_row + pk.row_count > h.pose_row_count) {
                ++result.rejected;
                continue;
            }
            rig::Pose pose;
            if (!decode_pose_rows(block.rows + pk.first_row, pk.row_count, *scratch, pose)) {
                ++result.rejected;
                continue;
            }
            layer.pose_keys.push_back(LayerPoseKey{pk.key_id, pk.time, pk.easing, std::move(pose)});
        }
        std::sort(layer.pose_keys.begin(), layer.pose_keys.end(),
                  [](const LayerPoseKey& a, const LayerPoseKey& b) { return a.time < b.time; });

        result.layers.push_back(std::move(layer));
    }

    std::stable_sort(result.layers.begin(), result.layers.end(),
                     [](const Layer& a, const Layer& b) {
                         return a.uid != b.uid ? a.uid < b.uid : a.order < b.order;
                     });
    out = std::move(result);
    return true;
}

bool mask_allows_region(LayerMask mask, rig::Region region, rig::Role role) noexcept {
    switch (mask) {
    case LayerMask::Full:
        return true;
    case LayerMask::UpperBody:
        return region == rig::Region::Head || region == rig::Region::Torso ||
               region == rig::Region::LeftArm || region == rig::Region::RightArm ||
               region == rig::Region::Extras;
    case LayerMask::LowerBody:
        return region == rig::Region::LeftLeg || region == rig::Region::RightLeg ||
               role == rig::Role::Pelvis;
    case LayerMask::Arms:
        return region == rig::Region::LeftArm || region == rig::Region::RightArm;
    case LayerMask::Head:
        return region == rig::Region::Head || role == rig::Role::Neck || role == rig::Role::Head;
    case LayerMask::Face:
        return false;
    default:
        return true;
    }
}

bool mask_allows_face(LayerMask mask) noexcept {
    return mask == LayerMask::Full || mask == LayerMask::UpperBody || mask == LayerMask::Head ||
           mask == LayerMask::Face;
}

bool mask_allows_hands(LayerMask mask) noexcept {
    return mask == LayerMask::Full || mask == LayerMask::UpperBody || mask == LayerMask::Arms;
}

bool mask_allows_extras(LayerMask mask) noexcept {
    return mask == LayerMask::Full || mask == LayerMask::UpperBody;
}

bool mask_allows_control(LayerMask mask, int control_index) noexcept {
    if (mask == LayerMask::Full)
        return true;
    if (mask == LayerMask::Face)
        return false;
    // Exact rig::Control enum layout (dolly_rig_pose.hpp):
    // 0 HeadPitch, 1 HeadYaw, 14 HeadRoll -> Head/UpperBody
    // 2 SpineBend, 3 SpineTwist, 15 SpineLean -> UpperBody
    // 4..9 ArmRaiseL..ElbowR -> UpperBody/Arms
    // 10..13 LegStrideL..KneeR -> LowerBody
    switch (rig::Control(control_index)) {
    case rig::Control::HeadPitch:
    case rig::Control::HeadYaw:
    case rig::Control::HeadRoll:
        return mask == LayerMask::Head || mask == LayerMask::UpperBody;
    case rig::Control::SpineBend:
    case rig::Control::SpineTwist:
    case rig::Control::SpineLean:
        return mask == LayerMask::UpperBody;
    case rig::Control::ArmRaiseL:
    case rig::Control::ArmSwingL:
    case rig::Control::ArmRaiseR:
    case rig::Control::ArmSwingR:
    case rig::Control::ElbowL:
    case rig::Control::ElbowR:
        return mask == LayerMask::UpperBody || mask == LayerMask::Arms;
    case rig::Control::LegStrideL:
    case rig::Control::LegStrideR:
    case rig::Control::KneeL:
    case rig::Control::KneeR:
        return mask == LayerMask::LowerBody;
    default:
        return mask == LayerMask::Full;
    }
}

float evaluate_layer_weight(const Layer& layer, double time) noexcept {
    const float base_w = clamp01(layer.weight);
    if (layer.weight_keys.empty())
        return base_w;
    if (time <= layer.weight_keys.front().time)
        return clamp01(base_w * layer.weight_keys.front().weight);
    if (time >= layer.weight_keys.back().time)
        return clamp01(base_w * layer.weight_keys.back().weight);
    for (std::size_t i = 0; i + 1 < layer.weight_keys.size(); ++i) {
        const auto& a = layer.weight_keys[i];
        const auto& b = layer.weight_keys[i + 1];
        if (time >= a.time && time <= b.time) {
            const double span = b.time - a.time;
            const float u = span > 1e-7 ? eval_ease(a.easing, float((time - a.time) / span)) : 0.0f;
            return clamp01(base_w * lerp_f(a.weight, b.weight, u));
        }
    }
    return base_w;
}

bool evaluate_layer_pose(const Layer& layer, double time, rig::Pose& out) noexcept {
    if (layer.pose_keys.empty())
        return false;
    if (time <= layer.pose_keys.front().time) {
        out = layer.pose_keys.front().pose;
        return true;
    }
    if (time >= layer.pose_keys.back().time) {
        out = layer.pose_keys.back().pose;
        return true;
    }
    for (std::size_t i = 0; i + 1 < layer.pose_keys.size(); ++i) {
        const auto& a = layer.pose_keys[i];
        const auto& b = layer.pose_keys[i + 1];
        if (time >= a.time && time <= b.time) {
            const double span = b.time - a.time;
            const float u = span > 1e-7 ? eval_ease(a.easing, float((time - a.time) / span)) : 0.0f;
            interpolate_pose(a.pose, b.pose, u, out);
            return true;
        }
    }
    out = layer.pose_keys.back().pose;
    return true;
}

rig::Pose evaluate_stack(const LayerStack& stack, std::uint32_t uid, double time,
                         const rig::Pose& base_pose, const rig::Skeleton* skeleton,
                         const std::vector<rig::BoneClass>* classes) {
    rig::Pose acc = base_pose;
    bool any_solo = false;
    for (const auto& l : stack.layers) {
        if (l.uid == uid && !l.muted && l.solo) {
            any_solo = true;
            break;
        }
    }
    for (const auto& l : stack.layers) {
        if (l.uid != uid || l.muted)
            continue;
        if (any_solo && !l.solo)
            continue;
        const float w = evaluate_layer_weight(l, time);
        if (w <= 1e-5f)
            continue;
        rig::Pose lp;
        if (!evaluate_layer_pose(l, time, lp))
            continue;
        const bool additive = (l.mode == LayerMode::Additive);

        // Quick controls
        for (std::size_t i = 0; i < rig::kControlCount; ++i) {
            if (!mask_allows_control(l.mask, int(i)))
                continue;
            const float val = additive ? (acc.controls[i] + lp.controls[i] * w)
                                       : lerp_f(acc.controls[i], lp.controls[i], w);
            acc.controls[i] = rig::clamp_control(rig::Control(i), val);
        }
        // Details (Hands, Face, Extras, FaceExpr, FaceLR)
        for (std::size_t i = 0; i < rig::kDetailCount; ++i) {
            if (!mask_allows_detail(l.mask, i))
                continue;
            const float a = float(acc.details[i]);
            const float b = float(lp.details[i]);
            const float val = additive ? (a + b * w) : lerp_f(a, b, w);
            acc.details[i] = std::int8_t(rig::clamp_detail(rig::Detail(i), val));
        }
        // Root offset & rotation (Full or LowerBody)
        if (l.mask == LayerMask::Full || l.mask == LayerMask::LowerBody) {
            for (int i = 0; i < 3; ++i) {
                const float p = additive ? (acc.root_pos[i] + lp.root_pos[i] * w)
                                         : lerp_f(acc.root_pos[i], lp.root_pos[i], w);
                const float r = additive ? (acc.root_rot[i] + lp.root_rot[i] * w)
                                         : lerp_f(acc.root_rot[i], lp.root_rot[i], w);
                acc.root_pos[i] = std::clamp(p, -rig::kRootPositionLimit, rig::kRootPositionLimit);
                acc.root_rot[i] = std::clamp(r, -rig::kRootAngleLimit, rig::kRootAngleLimit);
            }
        }
        // Bone overrides (SO(3) slerp / quaternion composition)
        for (const auto& lb : lp.bones) {
            if (!bone_allowed_by_mask(l.mask, lb.key, skeleton, classes))
                continue;
            auto* dst = find_or_add_bone(acc, lb.key);
            const rig::Quat q_base =
                euler_deg_to_quat(dst->angles.pitch, dst->angles.yaw, dst->angles.roll);
            const rig::Quat q_layer =
                euler_deg_to_quat(lb.angles.pitch, lb.angles.yaw, lb.angles.roll);
            rig::Quat q_res{};
            if (additive) {
                const rig::Quat q_delta = quat_slerp(rig::Quat{0, 0, 0, 1}, q_layer, w);
                q_res = quat_mul(q_base, q_delta);
            } else {
                q_res = quat_slerp(q_base, q_layer, w);
            }
            quat_to_euler_deg(q_res, dst->angles.pitch, dst->angles.yaw, dst->angles.roll);
        }
    }
    return acc;
}

} // namespace dolly::anim_layers
